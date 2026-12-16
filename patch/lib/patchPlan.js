import { existsSync } from 'node:fs'
import { copyFile, mkdir, realpath, rm } from 'node:fs/promises'
import { basename, dirname, join, relative, resolve } from 'node:path'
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
import { candLi } from './drift.js'
import {
  driftReason,
  reportLi,
  ruleIdLi,
  upstreamReportLi
} from './patchReport.js'

// Every rule runs against the tree in memory, the result is written as a
// whole or not at all.

const // State of an add whose file is neither the template nor a copy of an
  // older template: the rules after it on the file settle it.
  ST_PENDING = 3,
  // Git processes one run keeps in flight: a directory costs one process, and
  // a source tree holds thousands.
  GIT_PAR = 8,
  // Runs `fn` over `item_li` with at most `limit` calls in flight: every worker
  // takes the next item until the list is exhausted. Keeps the order of the
  // results.
  parMap = async (item_li, limit, fn) => {
    const out_li = new Array(item_li.length)
    let next = 0
    const worker = async () => {
      while (next < item_li.length) {
        const idx = next
        ++next
        out_li[idx] = await fn(item_li[idx])
      }
    }
    await Promise.all(
      Array.from({ length: Math.min(limit, item_li.length) }, worker)
    )
    return out_li
  },
  // An absent state file is a fresh tree: no rule was applied here yet.
  stateLoad = async (state_path) =>
    existsSync(state_path)
      ? JSON.parse(await read(state_path))
      : { tag: '', rule_map: {} },
  // An added file is unapplied while absent and a removed one while present.
  // Returns [state, text]: the content of a removal. The plan has read the
  // template of an add once and hands over its hash, the template is what
  // the judgment answers to, and the target is the one file read here.
  fileState = async (rule, path, record, template_sha) => {
    if (rule.op === OP_REMOVE_FILE)
      return existsSync(path) ? [ST_NONE, await read(path)] : [ST_DONE, '']
    if (!existsSync(path)) return [ST_NONE, '']
    const dest = sha(await read(path))
    if (dest === template_sha) return [ST_DONE, '']
    // The template moved on since this rule wrote the file: the new one goes
    // over it and the rules after it on the file run on it again.
    if (record && record.after !== template_sha) return [ST_NONE, '']
    // Neither the template nor the record tells whose file this is: the
    // rules after it on the same file decide once they were judged.
    return [ST_PENDING, '']
  },
  // The lines of a text and the offsets of their first characters, what a
  // drift report needs to point at lines without splitting the text again.
  lineSplit = (text) => {
    const line_li = text.split('\n'),
      offset_li = [0]
    for (let at = text.indexOf('\n'); at >= 0; at = text.indexOf('\n', at + 1))
      offset_li.push(at + 1)
    return [line_li, offset_li]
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
    const name_li = await parMap(
      [...dir_map],
      GIT_PAR,
      async ([dir, names]) => {
        const [code, out] = await cmdRun(
          ['git', 'diff', '--name-only', '--relative', 'HEAD', '--', ...names],
          resolve(root_dir, dir)
        )
        return code === 0
          ? out
              .split('\n')
              .filter(Boolean)
              .map((name) => (dir === '.' ? name : dir + '/' + name))
          : []
      }
    )
    return new Set(name_li.flat())
  }

export const ERR_MIXED = 4, // part of the tree is patched
  ERR_IO = 5, // a file or a git command failed
  // Runs every rule against the tree in memory.
  //   item_li: one { rule, state, text, hit_li, reason } per rule in rule
  //            order; `text` is what the rule was judged on.
  //   file_map: path -> { orig, text } of every file a rule changed, `orig`
  //             is what the run started from, the template of an add.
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
        const [state_code, text] = await fileState(rule, path, record)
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
        // The plan reads the template of the add once: its hash is the
        // baseline the judgment answers to, its text is what the later rules
        // of the file start from.
        const template = await read(resolve(embed_dir, rule.from ?? rule.file)),
          template_sha = sha(template),
          [state_code] = await fileState(rule, path, record, template_sha)
        if (state_code === ST_NONE) {
          record_map[rule.id] = {
            file: rule.file,
            before: null,
            after: template_sha
          }
          // A later rule may edit the file this one is about to create. The
          // template is what the copy puts down, so a run without a later
          // edit writes nothing over it.
          file_map.set(path, { orig: template, text: template })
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
          hit_li,
          before_sha
        } = ruleState(entry.text, rule, record, dirty_set.has(rule.file))
      if (state_code === ST_NONE) {
        record_map[rule.id] = {
          file: rule.file,
          before: before_sha,
          after: sha(text)
        }
        entry.text = text
      }
      const item = {
        rule,
        state: state_code,
        text: entry.text,
        hit_li,
        reason: state_code === ST_DRIFT ? driftReason(rule, hit_li) : '',
        // Where the anchor may have moved to: a drift only points, no rule
        // is rewritten.
        cand_li: state_code === ST_DRIFT ? candLi(entry.text, rule.anchor) : []
      }
      // The report of a drift names lines: the revision is split once and
      // every rule that drifts on the file shares the split.
      if (state_code === ST_DRIFT) {
        const split = entry.split
        if (split === undefined || split[0] !== entry.text)
          entry.split = [entry.text, ...lineSplit(entry.text)]
        item.line_li = entry.split[1]
        item.offset_li = entry.split[2]
      }
      item_li.push(item)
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
      file_li = [...new Set(record_li.map((record) => record.file))],
      added_set = new Set(
        file_li.filter((file) =>
          record_li.some(
            (record) => record.file === file && record.before === null
          )
        )
      )
    await Promise.all(
      [...added_set].map((file) => rm(resolve(root_dir, file), { force: true }))
    )
    // One checkout a repository: git writes the index of a repo, so two
    // checkouts in the same one would contend for its lock. A DEPS checkout
    // is a repo of its own, so the top level of the directory decides.
    const dir_map = new Map()
    for (const file of file_li) {
      if (added_set.has(file)) continue
      const dir = dirname(file)
      dir_map.set(dir, [...(dir_map.get(dir) ?? []), file])
    }
    const dir_li = await parMap([...dir_map], GIT_PAR, async ([dir, files]) => {
        const abs_dir = await realpath(resolve(root_dir, dir)),
          [code, out] = await cmdRun(
            ['git', 'rev-parse', '--show-toplevel'],
            abs_dir
          ),
          repo = code === 0 ? out.trim() : abs_dir
        return [
          repo,
          files.map((file) => relative(repo, join(abs_dir, basename(file))))
        ]
      }),
      repo_map = new Map()
    for (const [repo, names] of dir_li)
      repo_map.set(repo, [...(repo_map.get(repo) ?? []), ...names])
    const err_li = (
      await parMap([...repo_map], GIT_PAR, async ([repo, names]) => {
        const [code, out] = await cmdRun(
          ['git', 'checkout', '--', ...names],
          repo
        )
        return code === 0 ? [] : [[ERR_IO, repo, out.trim()]]
      })
    ).flat()
    if (err_li.length) return [ERR_IO, err_li]
    await rm(state_path)
    return [0, file_li]
  },
  ERR_UPSTREAM = 6, // a git fetch or diff failed
  // Every file a patch covers: the rules of the table and the ones the state
  // file remembers, each once and sorted, so two runs print the same list.
  patchFileLi = (rule_li, state) =>
    [
      ...new Set([
        ...rule_li.map((rule) => rule.file),
        ...Object.values(state.rule_map).map((record) => record.file)
      ])
    ].sort(),
  // What upstream changed in the files the patches cover, between `tag` and
  // HEAD. The tags are fetched first: a shallow checkout carries only the
  // one it was synced to. Returns [0, report lines] or [ERR_UPSTREAM, line].
  upstreamDiff = async (rule_li, src_dir, state_path, tag, is_full) => {
    const file_li = patchFileLi(rule_li, await stateLoad(state_path))
    if (file_li.length === 0)
      return [0, upstreamReportLi(tag, file_li, '', is_full)]
    const [fetch_code, fetch_out] = await cmdRun(
      ['git', 'fetch', '--tags'],
      src_dir
    )
    if (fetch_code !== 0)
      return [
        ERR_UPSTREAM,
        ['✗ [' + ERR_UPSTREAM + '] git fetch --tags: ' + fetch_out.trim()]
      ]
    const [code, out] = await cmdRun(
      [
        'git',
        'diff',
        ...(is_full ? [] : ['--stat']),
        tag + '..HEAD',
        '--',
        ...file_li
      ],
      src_dir
    )
    // A tag the tree does not have is the report, not a diff.
    return code === 0
      ? [0, upstreamReportLi(tag, file_li, out, is_full)]
      : [ERR_UPSTREAM, ['✗ [' + ERR_UPSTREAM + '] ' + out.trim()]]
  }
