#!/usr/bin/env -S bun
import { existsSync } from 'node:fs'
import { join } from 'node:path'
import read from '@1-/read'
import { argTake, errExit, errLiShow, optOf } from '../lib/arg.js'
import cmdRun from '../lib/cmd.js'
import { ROOT } from '../lib/path.js'
import { patchCheck } from '../patch/lib/patchPlan.js'
import { ERR_DRIFT as PATCH_DRIFT } from '../patch/lib/ruleApply.js'
import { moduleLi, ruleLi } from '../patch/lib/ruleRegistry.js'
import {
  argNameLi,
  argReadSet,
  argUnreadLi,
  argWarnLi
} from '../tool/lib/featureCheck.js'
import { FEATURE_LI, LINK_LI } from './lib/featureTable.js'
import {
  OPT_IS_DRY,
  OPT_REMOTE,
  OPT_SKIP_CIPD,
  OPT_SYNC,
  OPT_TAG as SYNC_TAG,
  syncRun
} from './lib/syncRun.js'

export const OPT_IS_CHECK = 1, // compare and report only, the default
  OPT_IS_SYNC = 2, // bring the tree to the target tag
  OPT_IS_BUILD = 3, // try the four presets, a full build each
  OPT_TAG = 4, // the target tag, skips the network query
  OPT_IS_STRICT = 5 // a drift or an unread argument is an error

const USAGE =
    'usage: ./script/chromiumBump.js [--check-only | --sync] [--build]\n' +
    '              [--skip-cipd] [--dry-run] [--tag <ver>] [--remote <url>] [--strict]\n' +
    '--remote is where the sync of --sync fetches the tag from, --skip-cipd\n' +
    'leaves the cipd packages of the sync out, --dry-run prints its plan.\n' +
    'an option takes the next argument as its value, or --name=<value>; a value\n' +
    'starting with - is taken only when it is a negative number.',
  SPEC = {
    '--check-only': [OPT_IS_CHECK, true],
    '--sync': [OPT_IS_SYNC, true],
    '--build': [OPT_IS_BUILD, true],
    '--skip-cipd': [OPT_SKIP_CIPD, true],
    '--dry-run': [OPT_IS_DRY, true],
    '--tag': [OPT_TAG],
    '--remote': [OPT_REMOTE],
    '--strict': [OPT_IS_STRICT, true]
  },
  // The channel API: the newest stable version comes first.
  VER_URL =
    'https://versionhistory.googleapis.com/v1/chrome/platforms/all' +
    '/channels/stable/versions?page_size=1',
  QUERY_MS = 10000,
  // A release tag, four numbers: one version names several commits,
  // `refs/tags/<ver>` is the one that was released.
  VER_RE = /^\d+\.\d+\.\d+\.\d+$/,
  // The presets a build step tries in order, each a full build.
  BUILD_LI = [
    'preset-minimal',
    'preset-standard',
    'preset-full',
    'preset-full,jit'
  ]

export const ERR_ARGS = 2, // a bad option or a tag that is not four numbers
  ERR_VER = 3, // the version query failed
  ERR_DRIFT = 4, // a rule drifted and `--strict` is set
  ERR_ARG = 5, // an argument is never read and `--strict` is set
  ERR_SYNC = 6, // the sync failed
  ERR_BUILD = 7, // a preset failed to build
  ERR_PATCH = 8, // a rule is malformed or the tree cannot be patched
  // Numeric order of two four-part versions: -1, 0 or 1.
  verCmp = (a, b) => {
    const a_li = a.split('.').map(Number),
      b_li = b.split('.').map(Number)
    for (let idx = 0; idx < 4; ++idx)
      if (a_li[idx] !== b_li[idx]) return a_li[idx] < b_li[idx] ? -1 : 1
    return 0
  },
  // The newest stable version of the release channel, '' when the query
  // failed or answered with something that is not a four-part version.
  verQuery = async (fetch_fn = fetch) => {
    try {
      const res = await fetch_fn(VER_URL, {
          signal: AbortSignal.timeout(QUERY_MS)
        }),
        { versions } = res.ok ? await res.json() : {},
        ver = versions?.[0]?.version ?? ''
      return VER_RE.test(ver) ? ver : ''
    } catch {
      return ''
    }
  },
  // The four presets in order, each a `script/build.js` of its own. That
  // script prints the build key; the first failure stops the run.
  buildRun = async (root_dir) => {
    for (const feature_text of BUILD_LI) {
      console.log('\n$ bun script/build.js --features ' + feature_text)
      const [code] = await cmdRun(
        ['bun', 'script/build.js', '--features', feature_text],
        root_dir,
        true
      )
      if (code !== 0) return code
    }
    return 0
  },
  // One run of the bump: version, the sync when asked, the patch and
  // argument report, the build when asked. Prints the report and returns the
  // exit code; nothing is written before `--sync` and nothing is built
  // before `--build`.
  bumpRun = async (root_dir, rule_li, opt_li = [], fetch_fn = fetch) => {
    const engine_dir = join(root_dir, 'engine'),
      src_dir = join(engine_dir, 'src'),
      is_check = optOf(opt_li, OPT_IS_CHECK, false),
      is_sync = optOf(opt_li, OPT_IS_SYNC, false),
      is_build = optOf(opt_li, OPT_IS_BUILD, false),
      is_strict = optOf(opt_li, OPT_IS_STRICT, false),
      tag_opt = optOf(opt_li, OPT_TAG),
      pinned = (await read(join(engine_dir, 'chromium.ver'))).trim()
    if (tag_opt !== undefined && !VER_RE.test(tag_opt)) {
      console.error('✗ [' + ERR_ARGS + '] not a four-part tag: ' + tag_opt)
      return ERR_ARGS
    }
    if (is_check && (is_sync || is_build)) {
      console.error(
        '✗ [' +
          ERR_ARGS +
          '] --check-only cannot be combined with --sync or --build'
      )
      return ERR_ARGS
    }
    // `--tag` is offline on purpose: no query, no guess about the channel.
    const latest = tag_opt ?? (await verQuery(fetch_fn))
    if (!latest) {
      console.error('✗ [' + ERR_VER + '] no stable version from ' + VER_URL)
      return ERR_VER
    }
    // A pinned version ahead of the channel is not a downgrade: the tree
    // stays where it is until the channel passes it.
    const target = tag_opt ?? (verCmp(latest, pinned) > 0 ? latest : pinned),
      cmp = verCmp(target, pinned)
    console.log('== version ==')
    console.log(
      'version: ' +
        (cmp > 0
          ? 'upgrade ' + pinned + ' -> ' + target
          : cmp < 0
            ? 'target ' + target + ' is older than pinned ' + pinned
            : 'no new version, pinned ' + pinned) +
        (tag_opt === undefined
          ? ', latest stable ' + latest
          : ', tag ' + tag_opt)
    )
    if (is_sync) {
      console.log('\n== sync ==')
      // The fetch of the tag follows --remote when the line names a source;
      // --dry-run keeps the sync to its printed plan, --skip-cipd leaves
      // the cipd packages of DEPS out.
      const [code, out] = await syncRun(engine_dir, [
        [OPT_SYNC, true],
        [SYNC_TAG, target],
        [OPT_REMOTE, optOf(opt_li, OPT_REMOTE)],
        [OPT_IS_DRY, optOf(opt_li, OPT_IS_DRY, false)],
        [OPT_SKIP_CIPD, optOf(opt_li, OPT_SKIP_CIPD, false)]
      ])
      if (code !== 0) {
        console.error('✗ [' + ERR_SYNC + '] sync exited ' + code + ': ' + out)
        return ERR_SYNC
      }
    }
    console.log('\n== patch ==')
    const [patch_code, line_li] = await patchCheck(
      rule_li,
      src_dir,
      join(root_dir, 'embed', 'patch'),
      join(engine_dir, 'patch_state.json')
    )
    line_li.forEach((line) => console.log(line))
    if (patch_code !== 0 && patch_code !== PATCH_DRIFT) return ERR_PATCH
    console.log('\n== args ==')
    // No source tree, no BUILD.gn or .gni to read an argument in.
    const unread_li = existsSync(src_dir)
      ? argUnreadLi(
          FEATURE_LI,
          LINK_LI,
          await argReadSet(src_dir, argNameLi(FEATURE_LI, LINK_LI))
        )
      : null
    if (unread_li === null)
      console.log('args: skipped, no source tree at ' + src_dir)
    else if (unread_li.length === 0)
      console.log('args: every upstream argument is read by the tree')
    else argWarnLi(unread_li).forEach((line) => console.log(line))
    if (is_build) {
      console.log('\n== build ==')
      const code = await buildRun(root_dir)
      if (code !== 0) {
        console.error('✗ [' + ERR_BUILD + '] build exited ' + code)
        return ERR_BUILD
      }
    }
    if (patch_code === PATCH_DRIFT && is_strict) return ERR_DRIFT
    if (unread_li !== null && unread_li.length > 0 && is_strict) return ERR_ARG
    return 0
  }

if (import.meta.main) {
  const [opt_li] = argTake(SPEC, USAGE)
  try {
    const [rule_li, err_li] = await ruleLi(moduleLi())
    if (errLiShow(err_li)) process.exit(ERR_PATCH)
    process.exit(await bumpRun(ROOT, rule_li, opt_li))
  } catch (err) {
    errExit(ERR_PATCH, err.message)
  }
}
