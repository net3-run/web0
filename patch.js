#!/usr/bin/env -S bun
import { existsSync } from 'node:fs'
import { copyFile, mkdir, rm } from 'node:fs/promises'
import { basename, dirname, resolve } from 'node:path'
import read from '@1-/read'
import write from '@3-/write'
import cmdRun from './tool/lib/cmdRun.js'
import {
  OP_ADD,
  OP_REMOVE_FILE,
  ST_DONE,
  ST_DRIFT,
  ST_NONE,
  ruleState,
  sha
} from './patch/lib/ruleApply.js'
import { ERR_RULE, moduleLi, ruleLi } from './patch/lib/ruleRegistry.js'

const USAGE =
    'usage: ./patch.js [--check | --apply | --revert] [--root <dir>] [--embed <dir>]\n' +
    '                  [--state <file>] [--tag <ver>] [--module <file>...]',
  ROOT_DIR = resolve(import.meta.dirname, 'engine/src'),
  EMBED_DIR = resolve(import.meta.dirname, 'embed/patch'),
  STATE_PATH = resolve(import.meta.dirname, 'engine/patch_state.json'),
  VER_PATH = resolve(import.meta.dirname, 'engine/chromium.ver'),
  // What to do with the tree.
  CMD_CHECK = 1,
  CMD_APPLY = 2,
  CMD_REVERT = 3,
  CMD_MAP = {
    '--check': CMD_CHECK,
    '--apply': CMD_APPLY,
    '--revert': CMD_REVERT
  },
  OPT_LI = ['--root', '--embed', '--state', '--tag', '--module'],
  PAD = 3, // context lines before and after a hit
  // State of an add whose file is neither the template nor a copy of an
  // older template: the rules after it on the file settle it.
  ST_PENDING = 3,
  ERR_ARGS = 1, // unknown option
  ERR_IO = 5, // a file or a git command failed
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
  },
  // Why a rule with an anchor drifted.
  driftReason = (rule, hit_li) =>
    hit_li.length === 0
      ? 'anchor not found'
      : hit_li.length !== (rule.expect ?? 1)
        ? 'expect ' + (rule.expect ?? 1) + ', hit ' + hit_li.length
        : 'patched at some hits only',
  lineNo = (text, index) => text.slice(0, index).split('\n').length,
  // `pad` lines around a hit, `>` marks the lines the hit covers.
  ctxLi = (text, hit, pad = PAD) => {
    const line_li = text.split('\n'),
      from = lineNo(text, hit.index),
      to =
        from +
        text.slice(hit.index, hit.index + hit.length).split('\n').length -
        1,
      first = Math.max(1, from - pad),
      last = Math.min(line_li.length, to + pad),
      width = String(last).length
    return line_li.slice(first - 1, last).map((line, idx) => {
      const no = first + idx
      return (
        (no >= from && no <= to ? '>' : ' ') +
        ' ' +
        String(no).padStart(width) +
        ' | ' +
        line
      )
    })
  },
  // The report of every drifted rule.
  reportLi = (item_li) =>
    item_li.flatMap(({ rule, state, text, hit_li, reason }) => {
      if (state !== ST_DRIFT) return []
      return [
        '✗ [' + ERR_DRIFT + '] ' + rule.id + ' ' + rule.file,
        // A string anchor may hold newlines: quoted it stays on one line.
        '  anchor ' +
          (typeof rule.anchor === 'string'
            ? JSON.stringify(rule.anchor)
            : String(rule.anchor)),
        '  ' + reason
      ].concat(
        hit_li.flatMap((hit) => ctxLi(text, hit).map((line) => '  ' + line))
      )
    }),
  // Ids of the rules in a state.
  idLi = (item_li, state) =>
    item_li.filter((item) => item.state === state).map((item) => item.rule.id)

// Runs every rule against the tree in memory.
//   item_li: one { rule, state, text, hit_li, reason } per rule in rule
//            order; `text` is what the rule was judged on.
//   file_map: path -> { orig, text } of every file a rule changed, `orig`
//             is null for a file an add rule is about to create.
//   record_map: the record of each rule applied in this run.
export const ERR_DRIFT = 3, // an anchor moved
  ERR_MIXED = 4, // part of the tree is patched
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
      drift_li = idLi(item_li, ST_DRIFT),
      none_li = idLi(item_li, ST_NONE),
      done_li = idLi(item_li, ST_DONE)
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
  },
  // Returns [cmd, option map, bad argument].
  argParse = (arg_li) => {
    const opt_map = { module_li: [] }
    let cmd = CMD_CHECK
    for (let idx = 0; idx < arg_li.length; ++idx) {
      const arg = arg_li[idx]
      // hasOwn keeps inherited keys like `toString` out of the command map.
      if (Object.hasOwn(CMD_MAP, arg)) cmd = CMD_MAP[arg]
      else {
        if (!OPT_LI.includes(arg)) return [cmd, opt_map, arg]
        const value = arg_li[++idx]
        if (value === undefined) return [cmd, opt_map, arg + ' needs a value']
        if (arg === '--module') opt_map.module_li.push(value)
        else opt_map[arg.slice(2)] = value
      }
    }
    return [cmd, opt_map, '']
  }

if (import.meta.main) {
  const arg_li = Bun.argv.slice(2)
  if (arg_li.includes('--help') || arg_li.includes('-h')) {
    console.log(USAGE)
    process.exit(0)
  }
  const [cmd, { module_li, ...opt_map }, bad] = argParse(arg_li)
  if (bad) {
    console.error('unknown option: ' + bad + '\n' + USAGE)
    process.exit(ERR_ARGS)
  }
  const root_dir = opt_map.root ? resolve(opt_map.root) : ROOT_DIR,
    embed_dir = opt_map.embed ? resolve(opt_map.embed) : EMBED_DIR,
    state_path = opt_map.state ? resolve(opt_map.state) : STATE_PATH
  try {
    if (cmd === CMD_REVERT) {
      const [code, out] = await patchRevert(root_dir, state_path)
      if (code === 0) {
        out.forEach((file) => console.log('- ' + file))
        console.log('patch: reverted ' + out.length)
      } else
        for (const [, file, reason] of out)
          console.log('✗ [' + code + '] ' + file + ': ' + reason)
      process.exit(code)
    }
    const [rule_li, err_li] = await ruleLi(moduleLi(module_li))
    for (const [code, id, reason] of err_li)
      console.log('✗ [' + code + '] ' + id + ': ' + reason)
    if (err_li.length) process.exit(ERR_RULE)
    if (cmd === CMD_CHECK) {
      const [code, line_li] = await patchCheck(
        rule_li,
        root_dir,
        embed_dir,
        state_path
      )
      line_li.forEach((line) => console.log(line))
      process.exit(code)
    }
    const tag =
        opt_map.tag ??
        (existsSync(VER_PATH) ? (await read(VER_PATH)).trim() : ''),
      [code, { item_li }] = await patchApply(
        rule_li,
        root_dir,
        embed_dir,
        state_path,
        tag
      )
    reportLi(item_li).forEach((line) => console.log(line))
    const fresh_li = idLi(item_li, ST_NONE),
      applied_li = code === 0 ? fresh_li : []
    applied_li.forEach((id) => console.log('+ ' + id))
    console.log(
      code === 0
        ? 'patch: applied ' +
            applied_li.length +
            ', kept ' +
            (item_li.length - applied_li.length)
        : 'patch: nothing applied, ' +
            idLi(item_li, ST_DRIFT).length +
            ' drifted'
    )
    process.exit(code)
  } catch (err) {
    console.error('✗ [' + ERR_IO + '] ' + err.message)
    process.exit(ERR_IO)
  }
}
