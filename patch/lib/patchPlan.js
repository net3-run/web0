import { existsSync } from 'node:fs'
import { copyFile, mkdir, rm } from 'node:fs/promises'
import { basename, dirname, resolve } from 'node:path'
import read from '@1-/read'
import write from '@3-/write'
import cmdRun from '../../lib/cmd.js'
import sha from '../../lib/sha.js'
import {
  ERR_DRIFT,
  OP_ADD,
  OP_REMOVE_FILE,
  ST_DONE,
  ST_DRIFT,
  ST_NONE,
  ruleState
} from './ruleApply.js'
import { driftReason, reportLi, ruleIdLi } from './patchReport.js'

// Every rule runs against the tree in memory, the result is written as a
// whole or not at all.

const // State of an add whose file is neither the template nor a copy of an
  // older template: the rules after it on the file settle it.
  ST_PENDING = 3,
  // An absent state file is a fresh tree: no rule was applied here yet.
  stateLoad = async (state_path) =>
    existsSync(state_path)
      ? JSON.parse(await read(state_path))
      : { tag: '', rule_map: {} },
  // An added file is unapplied while absent and a removed one while present.
  // Returns [state, text]: the template of an add, the content of a removal.
  fileState = async (rule, path, embed_dir, record) => {
    if (rule.op === OP_REMOVE_FILE)
      return existsSync(path) ? [ST_NONE, await read(path)] : [ST_DONE, '']
    const template = await read(resolve(embed_dir, rule.from ?? rule.file))
    if (!existsSync(path)) return [ST_NONE, template]
    const dest = sha(await read(path))
    if (dest === sha(template)) return [ST_DONE, template]
    // The template moved on since this rule wrote the file: the new one goes
    // over it and the rules after it on the file run on it again.
    if (record && record.after !== sha(template)) return [ST_NONE, template]
    // Neither the template nor the record tells whose file this is: the
    // rules after it on the same file decide once they were judged.
    return [ST_PENDING, template]
  },
  // Files that differ from HEAD, the paths a checkout carries patches on. A
  // tree outside git has none. Every DEPS repository is a git repo of its
  // own, so git runs in the directory of the file and names it relative.
  // Returns a Set of paths relative to the source root.
  dirtyLi = async (rule_li, root_dir) => {
    const dir_map = new Map()
    for (const { file, op } of rule_li) {
      // An added file is new to git and its directory may not exist yet.
      if (op === OP_ADD || !existsSync(resolve(root_dir, file))) continue
      const dir = dirname(file)
      dir_map.set(dir, [...(dir_map.get(dir) ?? []), basename(file)])
    }
    const out_li = []
    for (const [dir, name_li] of dir_map) {
      const [code, out] = await cmdRun(
        ['git', 'diff', '--name-only', '--relative', 'HEAD', '--', ...name_li],
        resolve(root_dir, dir)
      )
      if (code !== 0) continue
      for (const name of out.split('\n').filter(Boolean))
        out_li.push(dir === '.' ? name : dir + '/' + name)
    }
    return new Set(out_li)
  }

export const ERR_MIXED = 4, // part of the tree is patched
  ERR_IO = 5, // a file or a git command failed
  // Runs every rule against the tree in memory.
  //   item_li: one { rule, state, text, hit_li, reason } per rule in rule
  //            order; `text` is what the rule was judged on.
  //   file_map: path -> { orig, text } of every file a rule changed, `orig`
  //             is null for a file an add rule is about to create.
  //   record_map: the record of each rule applied in this run.
  patchPlan = async (rule_li, root_dir, embed_dir, state) => {
    const item_li = [],
      file_map = new Map(),
      record_map = {},
      dirty_set = await dirtyLi(rule_li, root_dir)
    for (const rule of rule_li) {
      const path = resolve(root_dir, rule.file),
        record = state.rule_map[rule.id]
      if (rule.op === OP_REMOVE_FILE) {
        const [state_code, text] = await fileState(
          rule,
          path,
          embed_dir,
          record
        )
        if (state_code === ST_NONE)
          record_map[rule.id] = {
            file: rule.file,
            before: sha(text),
            after: null
          }
        item_li.push({
          rule,
          state: state_code,
          text: '',
          hit_li: [],
          reason: ''
        })
        continue
      }
      if (rule.op === OP_ADD && !file_map.has(path)) {
        const [state_code, template] = await fileState(
          rule,
          path,
          embed_dir,
          record
        )
        if (state_code === ST_NONE) {
          record_map[rule.id] = {
            file: rule.file,
            before: null,
            after: sha(template)
          }
          // A later rule may edit the file this one is about to create.
          file_map.set(path, { orig: null, text: template })
        }
        item_li.push({
          rule,
          state: state_code,
          text: '',
          hit_li: [],
          reason:
            'exists and differs from embed/patch/' + (rule.from ?? rule.file)
        })
        continue
      }
      if (!file_map.has(path)) {
        const text = await read(path)
        file_map.set(path, { orig: text, text })
      }
      const entry = file_map.get(path),
        {
          state: state_code,
          text,
          hit_li
        } = ruleState(entry.text, rule, record, dirty_set.has(rule.file))
      if (state_code === ST_NONE) {
        record_map[rule.id] = {
          file: rule.file,
          before: sha(entry.text),
          after: sha(text)
        }
        entry.text = text
      }
      item_li.push({
        rule,
        state: state_code,
        text: entry.text,
        hit_li,
        reason: state_code === ST_DRIFT ? driftReason(rule, hit_li) : ''
      })
    }
    // An added file that differs from its template is ours when a later rule
    // on the same file is applied; a file no rule was applied to came from
    // somewhere else.
    for (const [idx, item] of item_li.entries())
      if (item.state === ST_PENDING)
        item.state = item_li
          .slice(idx + 1)
          .some(
            (later) =>
              later.rule.file === item.rule.file && later.state === ST_DONE
          )
          ? ST_DONE
          : ST_DRIFT
    return { item_li, file_map, record_map }
  },
  // [code, report lines] of a whole tree: unpatched, patched or neither.
  patchCheck = async (rule_li, root_dir, embed_dir, state_path) => {
    const { item_li } = await patchPlan(
        rule_li,
        root_dir,
        embed_dir,
        await stateLoad(state_path)
      ),
      drift_li = ruleIdLi(item_li, ST_DRIFT),
      none_li = ruleIdLi(item_li, ST_NONE),
      done_li = ruleIdLi(item_li, ST_DONE)
    if (drift_li.length) return [ERR_DRIFT, reportLi(item_li)]
    if (none_li.length && done_li.length)
      return [
        ERR_MIXED,
        [
          '✗ [' +
            ERR_MIXED +
            '] applied ' +
            done_li.length +
            ', unapplied ' +
            none_li.length +
            ': ' +
            none_li.join(', ')
        ]
      ]
    return [
      0,
      [
        'patch: ' +
          rule_li.length +
          ' rules, unapplied ' +
          none_li.length +
          ', applied ' +
          done_li.length
      ]
    ]
  },
  // Applies the unapplied rules. One drift leaves the tree untouched, and a
  // tree without an unapplied rule is not written to at all.
  // Returns [code, plan]; the report lines come from reportLi(plan.item_li).
  patchApply = async (rule_li, root_dir, embed_dir, state_path, tag) => {
    const state = await stateLoad(state_path),
      plan = await patchPlan(rule_li, root_dir, embed_dir, state),
      { item_li, file_map, record_map } = plan,
      fresh_li = item_li.filter((item) => item.state === ST_NONE)
    if (item_li.some((item) => item.state === ST_DRIFT))
      return [ERR_DRIFT, plan]
    if (fresh_li.length === 0) return [0, plan]
    for (const { rule } of fresh_li) {
      const path = resolve(root_dir, rule.file)
      if (rule.op === OP_ADD) {
        await mkdir(dirname(path), { recursive: true })
        await copyFile(resolve(embed_dir, rule.from ?? rule.file), path)
      } else if (rule.op === OP_REMOVE_FILE) await rm(path)
    }
    // After the copies: a rule may edit a file an add rule just created.
    for (const [path, { orig, text }] of file_map)
      if (text !== orig) await write(path, text)
    await write(
      state_path,
      JSON.stringify(
        { tag, rule_map: { ...state.rule_map, ...record_map } },
        null,
        2
      ) + '\n'
    )
    return [0, plan]
  },
  // Restores every path the state file remembers: an added file is deleted,
  // any other path goes back to HEAD. Returns [code, file list].
  patchRevert = async (root_dir, state_path) => {
    if (!existsSync(state_path)) return [0, []]
    const record_li = Object.values((await stateLoad(state_path)).rule_map),
      isAdded = (file) =>
        record_li.some(
          (record) => record.file === file && record.before === null
        ),
      file_li = [...new Set(record_li.map((record) => record.file))],
      done_li = [],
      err_li = []
    for (const file of file_li) {
      const path = resolve(root_dir, file)
      if (isAdded(file)) await rm(path, { force: true })
      else {
        // Every DEPS repository is a git repo of its own, so git runs in the
        // directory of the file, like the diff of the check does.
        const [code, out] = await cmdRun(
          ['git', 'checkout', '--', basename(file)],
          resolve(root_dir, dirname(file))
        )
        if (code !== 0) {
          err_li.push([ERR_IO, file, out.trim()])
          continue
        }
      }
      done_li.push(file)
    }
    if (err_li.length) return [ERR_IO, err_li]
    await rm(state_path)
    return [0, done_li]
  }
