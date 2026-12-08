#!/usr/bin/env -S bun
import { existsSync, statSync } from 'node:fs'
import { readdir } from 'node:fs/promises'
import { dirname, join, relative, resolve } from 'node:path'
import read from '@1-/read'
import { ISSUE_DIR, ROOT } from './lib/repo.js'

const USAGE =
    'usage: ./tool/issueRefCheck.js [-s|--strict] [-v|--verbose] [issue_dir_or_file...]',
  MD_EXT = '.md',
  LOCAL_PREFIX = './',
  ERR_CHECK_FAIL = 1, // exit code once a reference is broken
  ERR_REF_MISSING = 2, // a `../` reference or a link does not resolve
  ERR_REF_PENDING = 3, // a `./` path the card is about to create
  // Backtick paths in cards are relative to the repository root, so
  // `./crate/x`, `./engine/src/base/y` and `../git/chromium/z` share one base
  // directory. A path may pin a source location as
  // `./engine/src/base/a.cc:12` or `:12-30`.
  PATH_TOKEN_RE = /`((?:\.\.?\/)[^`\s]*)`/g,
  // The source tree of the release tag, the sub-repository the cards cite.
  SRC_PREFIX = './engine/src/',
  LINE_SUFFIX_RE = /:(\d+)(?:-(\d+))?$/,
  // `<name>`, `*` and `{a,b}` mark a pattern rather than a real path.
  PLACEHOLDER_RE = /[*<{]/,
  LINK_RE = /\]\(([^)\s]+)\)/g,
  URL_PREFIX_RE = /^[a-z][a-z0-9+.-]*:/i,
  // The last line of a file has no terminator.
  lineTotal = (text) =>
    text === '' ? 0 : text.split('\n').length - (text.endsWith('\n') ? 1 : 0),
  line_count_map = new Map(),
  lineCount = async (abs_path) => {
    if (!line_count_map.has(abs_path))
      line_count_map.set(abs_path, lineTotal(await read(abs_path)))
    return line_count_map.get(abs_path)
  },
  // Sorted so that the report is stable across platforms.
  mdList = async (path) => {
    if (!existsSync(path)) return []
    if (statSync(path).isFile()) return path.endsWith(MD_EXT) ? [path] : []
    const out_li = []
    for (const entry of await readdir(path, { withFileTypes: true }))
      out_li.push(...(await mdList(join(path, entry.name))))
    return out_li.sort()
  }

// A missing `../` reference is a broken pointer into a reference checkout.
// A missing file of the source tree is broken too, once the tree is synced;
// without the tree its paths wait for the sync like any other pending path.
// A missing `./` path is usually a file the card is about to create, so it is
// reported as pending and only fails in strict mode.
export const scanRef = async (text, ref_dir, link_dir) => {
  const bad_li = [],
    pending_li = []
  let total = 0
  const check = async (line_no, path, base_dir) => {
      ++total
      // The line suffix is not part of the path on disk.
      const hit = path.match(LINE_SUFFIX_RE),
        abs_path = resolve(base_dir, hit ? path.slice(0, hit.index) : path)
      if (!existsSync(abs_path)) {
        const sink_li = path.startsWith(SRC_PREFIX)
          ? // A file of the source tree is broken once the tree is synced.
            existsSync(resolve(base_dir, SRC_PREFIX))
            ? bad_li
            : pending_li
          : path.startsWith(LOCAL_PREFIX)
            ? pending_li
            : bad_li
        sink_li.push([line_no, path])
        return
      }
      if (!hit) return
      const reason = statSync(abs_path).isDirectory()
        ? 'is a directory'
        : Number(hit[2] ?? hit[1]) > (await lineCount(abs_path))
          ? 'line out of range'
          : ''
      if (reason) bad_li.push([line_no, path, reason])
    },
    line_li = text.split('\n')
  for (let idx = 0; idx < line_li.length; ++idx) {
    for (const [, path] of line_li[idx].matchAll(PATH_TOKEN_RE))
      if (!PLACEHOLDER_RE.test(path)) await check(idx + 1, path, ref_dir)
    for (const [, target] of line_li[idx].matchAll(LINK_RE)) {
      const dest = target.split('#')[0]
      if (dest && !URL_PREFIX_RE.test(dest) && !PLACEHOLDER_RE.test(dest))
        await check(idx + 1, dest, link_dir)
    }
  }
  return { bad_li, pending_li, total }
}

export const issueRefCheck = async (
  target_li,
  root_dir = ROOT,
  is_strict = false
) => {
  const bad_li = [],
    pending_li = []
  let file_total = 0,
    ref_total = 0
  for (const target of target_li) {
    const md_li = await mdList(resolve(root_dir, target))
    if (md_li.length === 0)
      bad_li.push([
        ERR_REF_MISSING,
        relative(root_dir, target),
        0,
        'no markdown found'
      ])
    for (const md_path of md_li) {
      const rel_path = relative(root_dir, md_path),
        {
          bad_li: cur_li,
          pending_li: cur_pending_li,
          total
        } = await scanRef(await read(md_path), root_dir, dirname(md_path)),
        collect = (src_li, code, dest_li) =>
          src_li.forEach(([line_no, ...rest_li]) =>
            dest_li.push([code, rel_path, line_no, ...rest_li])
          )
      ++file_total
      ref_total += total
      collect(cur_li, ERR_REF_MISSING, bad_li)
      collect(cur_pending_li, ERR_REF_PENDING, is_strict ? bad_li : pending_li)
    }
  }
  return { bad_li, pending_li, file_total, ref_total }
}

if (import.meta.main) {
  const target_li = []
  let is_strict = false,
    is_verbose = false
  for (const arg of Bun.argv.slice(2)) {
    if (arg === '-s' || arg === '--strict') is_strict = true
    else if (arg === '-v' || arg === '--verbose') is_verbose = true
    else if (arg === '--help' || arg === '-h') {
      console.log(USAGE)
      process.exit(0)
    } else if (arg.startsWith('-')) {
      console.error('unknown option: ' + arg)
      console.error(USAGE)
      process.exit(ERR_CHECK_FAIL)
    } else target_li.push(arg)
  }
  const { bad_li, pending_li, file_total, ref_total } = await issueRefCheck(
      target_li.length > 0 ? target_li : [ISSUE_DIR]
    ),
    line = ([code, md_path, line_no, ...rest_li]) =>
      '[' + code + '] ' + md_path + ':' + line_no + ' ' + rest_li.join(' ')
  bad_li.forEach((item) => console.log('✗ ' + line(item)))
  if (is_verbose) pending_li.forEach((item) => console.log('… ' + line(item)))
  console.log(
    'ref: ' +
      ref_total +
      ' in ' +
      file_total +
      ' files, bad ' +
      bad_li.length +
      ', pending ' +
      pending_li.length
  )
  process.exit(bad_li.length > 0 ? ERR_CHECK_FAIL : 0)
}
