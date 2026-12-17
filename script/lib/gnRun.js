import { existsSync } from 'node:fs'
import { rm } from 'node:fs/promises'
import { dirname, join, resolve } from 'node:path'
import write from '@3-/write'
import cmdRun from '../../lib/cmd.js'
import { depotFind } from '../../lib/depot.js'
import reach from '../../lib/graph.js'
import { optOf } from '../../lib/arg.js'
import { tripleLi } from '../../lib/host.js'
import { OUT_DIR, SRC_DIR, verRead } from '../../lib/path.js'
import {
  DEFAULT_FEATURE,
  FEATURE_LI,
  FEATURE_MAP,
  LINK_LI
} from './featureTable.js'
import { argsLi, buildKey } from './gnArg.js'

// One build of one feature set: the `args.gn` of its build directory, and
// `gn gen` as the first step of the build, which checks the arguments.

const ERR_TARGET = 2, // unknown target triple
  ERR_FEATURE = 3, // a feature that is not in the table
  ERR_IOS = 4, // iOS refuses the feature
  GN_ERR_LINE_N = 10, // the lines of a `gn` failure that reach the report
  // The first compiler cache on PATH, '' when there is none.
  ccWrapperFind = () =>
    ['sccache', 'ccache'].find((name) => Bun.which(name)) ?? '',
  // What a `gn` failure says, for the report. An error ends with the chain
  // of the files `gn` included to reach the failing one, down to the build
  // arg file: the chain tells where the file came from, not what went
  // wrong, and is cut at its first `See` line. A `See` on the first line
  // has no error to keep in front of it, so the whole output stays. A
  // script that failed prints its traceback at the end: longer than
  // GN_ERR_LINE_N, the output keeps its first lines and its last ones.
  gnErrText = (text) => {
    const line_li = text.trim().split('\n'),
      chain_i = line_li.findIndex((line) => line.startsWith('See ')),
      err_li = line_li.slice(0, chain_i > 0 ? chain_i : undefined),
      half_n = Math.ceil(GN_ERR_LINE_N / 2)
    return err_li.length <= GN_ERR_LINE_N
      ? err_li.join('\n')
      : [...err_li.slice(0, half_n), '…', ...err_li.slice(-half_n)].join('\n')
  },
  // Names of the arguments of `args.gn` the output warns about, '' when it
  // warns of none. A warning of `gn gen` names the line of `args.gn` an
  // argument that no buildfile declares sits on, and carries on as if the
  // argument was unspecified, so every warning has to fail the build: one
  // whose line cannot be read back is reported in the words of `gn`.
  badArgOf = (out, line_li) =>
    out
      .split('\n')
      .flatMap((line) => {
        const at = line.match(
          /^WARNING at build arg file .*:(\d+):\d+: Build argument has no effect/
        )
        if (!at) return []
        const name = line_li[at[1] - 1]?.match(/^([a-z0-9_]+) = /)
        return name ? [name[1]] : [line]
      })
      .join(', '),
  // `gn gen` names one undeclared argument a generation: the next run
  // names the next one, so the report tells the user to run again.
  GN_NEXT_HINT =
    ' (gn names one undeclared argument a generation, fix it and run again for the next)',
  // The verification of the arguments is the `gn gen` itself: one
  // generation writes the build and warns about an argument of `args.gn`
  // no buildfile declares. Returns [0, ''] or [ERR_GN, what `gn` said].
  gnVerify = async (out_dir, text, src_dir) => {
    // The tree carries its own `gn` once DEPS brought depot_tools. Without
    // it or without a source tree there is nothing to run the check with.
    const gn = depotFind(dirname(src_dir), 'gn')
    if (!gn || !existsSync(src_dir)) return [0, '']
    const [code, out] = await cmdRun([gn, 'gen', out_dir], src_dir)
    if (code !== 0) return [ERR_GN, gnErrText(out)]
    const bad = badArgOf(out, text.split('\n'))
    return bad ? [ERR_GN, bad + GN_NEXT_HINT] : [0, '']
  }

export const ERR_GN = 5, // `gn` failed, or does not declare an argument
  // Options of a run, given as [OPT_* constant, value].
  OPT_IS_GEN = 1, // write what the feature table generates, and stop
  OPT_TARGET_TRIPLE = 2, // the host by default
  OPT_FEATURES = 3, // comma separated, the presets and the implications expand
  OPT_CC_WRAPPER = 4, // name written as `cc_wrapper`, '' leaves it out
  OPT_IS_DRY = 5, // print `args.gn` instead of writing it
  OPT_VER = 6, // Chromium tag, `engine/chromium.ver` by default
  OPT_OUT_DIR = 7, // where `<build_key>/args.gn` goes
  OPT_SRC_DIR = 8, // the source root `gn` checks the arguments in
  // 9 is the ninja target of build.js, whose options reach `gnRun` too.
  OPT_TARGET_ENV = 10, // iOS: `device` or `simulator`, `device` by default
  // The options of the two entries that write `args.gn`, gnGen.js and
  // build.js: one table, so the two cannot drift apart.
  GN_SPEC = {
    '--dry-run': [OPT_IS_DRY, true],
    '--no-cc-wrapper': [OPT_CC_WRAPPER, ''],
    '--target': [OPT_TARGET_TRIPLE],
    '--target-env': [OPT_TARGET_ENV],
    '--features': [OPT_FEATURES],
    '--cc-wrapper': [OPT_CC_WRAPPER],
    '--ver': [OPT_VER],
    '--out': [OPT_OUT_DIR],
    '--src': [OPT_SRC_DIR]
  },
  // The option lines of the usage of both, to follow the name of the entry.
  GN_USAGE_OPT =
    ' [--dry-run] [--target <triple>] [--target-env <device|simulator>]\n' +
    '                        [--features <a,b,...>] [--cc-wrapper <name>] [--no-cc-wrapper]\n' +
    '                        [--ver <tag>] [--out <dir>] [--src <dir>]\n' +
    'an option takes the next argument as its value, or --name=<value>; a value\n' +
    'starting with - is taken only when it is a negative number.',
  // The features of a run: the ones of the command line, the default build
  // when the line names none. One parse for the two entries that write
  // `args.gn`, gnGen.js and build.js, so both name the same default build.
  featureLi = (opt_li) =>
    (optOf(opt_li, OPT_FEATURES) ?? DEFAULT_FEATURE).split(',').filter(Boolean),
  // One build of one feature set. Returns [0, { build_key, text, out_dir }]
  // or an error tuple; `out_dir` is empty for a dry run.
  gnRun = async (target_triple, name_li, opt_li = []) => {
    const target_li = tripleLi(target_triple)
    if (!target_li) return [ERR_TARGET, target_triple]
    const active_set = reach(name_li, FEATURE_MAP),
      entry_li = FEATURE_LI.filter((entry) => active_set.has(entry.feature)),
      unknown = [...active_set].find(
        (feature) => !entry_li.some((entry) => entry.feature === feature)
      )
    if (unknown) return [ERR_FEATURE, unknown]
    // A feature cannot be target conditional, so iOS refuses here.
    if (target_li[0] === 'ios') {
      const banned = entry_li.find((entry) => entry.is_ios_ban)
      if (banned) return [ERR_IOS, banned.feature]
    }
    const ver = optOf(opt_li, OPT_VER) ?? (await verRead()),
      build_key = buildKey(ver, target_triple, [...active_set]),
      cc_wrapper = optOf(opt_li, OPT_CC_WRAPPER) ?? ccWrapperFind(),
      // `cc_wrapper` sits behind the baseline: it is not a feature.
      [head_li, ...rest_li] = argsLi(
        target_li,
        active_set,
        FEATURE_LI,
        LINK_LI,
        optOf(opt_li, OPT_TARGET_ENV, 'device')
      ),
      line_li = [
        ...head_li,
        ...(cc_wrapper
          ? [
              '# Compiler cache found on PATH.',
              'cc_wrapper = "' + cc_wrapper + '"'
            ]
          : []),
        ...rest_li
      ],
      text = [
        '# Generated by script/gnGen.js, do not edit.',
        '# build key: ' + build_key,
        ...line_li,
        ''
      ].join('\n')
    if (optOf(opt_li, OPT_IS_DRY, false))
      return [0, { build_key, text, out_dir: '' }]
    const out_dir = resolve(optOf(opt_li, OPT_OUT_DIR, OUT_DIR), build_key),
      src_dir = optOf(opt_li, OPT_SRC_DIR, SRC_DIR),
      // A directory this run is about to make belongs to the run; one that
      // was there before belongs to its owner.
      is_new = !existsSync(out_dir)
    await write(join(out_dir, 'args.gn'), text)
    // `gn gen` of the verification is the first step of the build.
    const [verify_code, bad] = await gnVerify(out_dir, text, src_dir)
    if (verify_code) {
      // `gn` refused the arguments: the directory holds nothing but the
      // `args.gn` this run wrote, a shell for the next run to trip over.
      if (is_new) await rm(out_dir, { recursive: true, force: true })
      return [verify_code, bad]
    }
    return [0, { build_key, text, out_dir }]
  }
