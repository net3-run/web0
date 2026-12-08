import { existsSync, statSync } from 'node:fs'
import { readdir } from 'node:fs/promises'
import { dirname, join, relative, resolve } from 'node:path'
import read from '@1-/read'
import { MD_EXT, backtickLi } from '../../lib/md.js'
import { ROOT } from '../../lib/path.js'

// Every path and every link a markdown file of the issue tree names, checked
// against the repository and against the source tree.

const LOCAL_PREFIX = './',
  // The source tree of the release tag, the sub-repository the cards cite.
  SRC_PREFIX = './engine/src/',
  LINE_SUFFIX_RE = /:(\d+)(?:-(\d+))?$/,
  // A path in backticks is relative to the repository root, so `./crate/x`,
  // `./engine/src/base/y` and `../git/chromium/z` share one base directory.
  // It holds no blank and may pin a source location as
  // `./engine/src/base/a.cc:12` or `:12-30`.
  PATH_RE = /^\.\.?\/\S*$/,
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

export const ERR_REF_MISSING = 2, // a `../` reference or a link does not resolve
  ERR_REF_PENDING = 3, // a `./` path the card is about to create
  // A missing `../` reference is a broken pointer into a reference checkout.
  // A missing file of the source tree is broken too, once the tree is synced;
  // without the tree its paths wait for the sync like any other pending path.
  // A missing `./` path is usually a file the card is about to create, so it is
  // reported as pending and only fails in strict mode.
  refScan = async (text, ref_dir, link_dir) => {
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
    }
    const line_li = text.split('\n')
    for (const [idx, line] of line_li.entries()) {
      for (const path of backtickLi(line))
        if (PATH_RE.test(path) && !PLACEHOLDER_RE.test(path))
          await check(idx + 1, path, ref_dir)
      for (const [, target] of line.matchAll(LINK_RE)) {
        const dest = target.split('#')[0]
        if (dest && !URL_PREFIX_RE.test(dest) && !PLACEHOLDER_RE.test(dest))
          await check(idx + 1, dest, link_dir)
      }
    }
    return { bad_li, pending_li, total }
  },
  issueRefCheck = async (target_li, root_dir = ROOT, is_strict = false) => {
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
          } = await refScan(await read(md_path), root_dir, dirname(md_path)),
          collect = (src_li, code, dest_li) =>
            src_li.forEach(([line_no, ...rest_li]) =>
              dest_li.push([code, rel_path, line_no, ...rest_li])
            )
        ++file_total
        ref_total += total
        collect(cur_li, ERR_REF_MISSING, bad_li)
        collect(
          cur_pending_li,
          ERR_REF_PENDING,
          is_strict ? bad_li : pending_li
        )
      }
    }
    return { bad_li, pending_li, file_total, ref_total }
  }
