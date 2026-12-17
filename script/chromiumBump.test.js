import { chmod, mkdir } from 'node:fs/promises'
import { join } from 'node:path'
import { expect, test } from 'bun:test'
import read from '@1-/read'
import write from '@3-/write'
import { gitOf, testOf } from '../lib/test.js'
import { CAND_LINE, candLi } from '../patch/lib/drift.js'
import {
  ERR_UPSTREAM,
  patchCheck,
  upstreamDiff
} from '../patch/lib/patchPlan.js'
import { reportLi } from '../patch/lib/patchReport.js'
import {
  OP_REPLACE,
  ERR_DRIFT as PATCH_DRIFT,
  ST_DRIFT,
  ruleState
} from '../patch/lib/ruleApply.js'
import {
  argNameLi,
  argReadSet,
  argUnreadLi,
  argWarnLi
} from '../tool/lib/featureCheck.js'
import {
  ERR_ARG,
  ERR_ARGS,
  ERR_BUILD,
  ERR_DRIFT,
  ERR_SYNC,
  ERR_VER,
  OPT_IS_BUILD,
  OPT_IS_CHECK,
  OPT_IS_STRICT,
  OPT_IS_SYNC,
  OPT_TAG,
  bumpRun,
  verCmp,
  verQuery
} from './chromiumBump.js'
import { stepLi } from './lib/syncPlan.js'
import { OPT_REMOTE, OPT_SKIP_CIPD, OPT_IS_DRY } from './lib/syncRun.js'

const tmpMake = testOf('/tmp/web0-bump-'),
  TAG = '161.0.8207.0',
  NEW_TAG = '162.0.8300.0',
  OLD_TAG = '160.0.0.0',
  GITHUB = 'https://github.com/chromium/chromium.git',
  // An `engine/` and an `embed/` in the shape of the repository, with an
  // empty source tree: no rule of the table is read.
  treeMake = async () => {
    const base = await tmpMake(),
      root_dir = join(base, 'root')
    await mkdir(join(root_dir, 'engine', 'src'), { recursive: true })
    await mkdir(join(root_dir, 'embed', 'patch'), { recursive: true })
    await write(join(root_dir, 'engine', 'chromium.ver'), TAG + '\n')
    return [root_dir, base]
  },
  // The exit code of a run and every line it prints: a report of a function
  // is checked without reaching the terminal.
  outRun = async (fn) => {
    const line_li = [],
      log = console.log,
      err = console.error
    console.log = (...arg_li) => line_li.push(arg_li.join(' '))
    console.error = (...arg_li) => line_li.push(arg_li.join(' '))
    try {
      return [await fn(), line_li]
    } finally {
      console.log = log
      console.error = err
    }
  },
  // A `bun` on PATH that logs its command line; the one naming `fail_text`
  // as its feature list exits with 3.
  bunFake = async (base, fail_text = '') => {
    const bin_dir = join(base, 'bin'),
      log_path = join(base, 'bun.log'),
      fail_line = fail_text ? '[ "$3" = "' + fail_text + '" ] && exit 3\n' : ''
    await mkdir(bin_dir)
    await write(
      join(bin_dir, 'bun'),
      '#!/bin/sh\necho "$@" >> ' + log_path + '\n' + fail_line + 'exit 0\n'
    )
    await chmod(join(bin_dir, 'bun'), 0o755)
    process.env.PATH = bin_dir + ':' + process.env.PATH
    return log_path
  }

test('a four-part version compares by number', () => {
  expect(verCmp(TAG, TAG)).toBe(0)
  expect(verCmp(NEW_TAG, TAG)).toBe(1)
  expect(verCmp('161.0.8206.9', TAG)).toBe(-1)
})

test('the channel query answers the newest stable or nothing', async () => {
  const answer =
    (body, ok = true) =>
    async () => ({ ok, json: async () => body })
  expect(await verQuery(answer({ versions: [{ version: NEW_TAG }] }))).toBe(
    NEW_TAG
  )
  // A version that is not four numbers is no version.
  expect(await verQuery(answer({ versions: [{ version: '162.0' }] }))).toBe('')
  expect(await verQuery(answer({}, false))).toBe('')
  expect(
    await verQuery(async () => {
      throw new Error('offline')
    })
  ).toBe('')
})

test('--check-only reports three sections and leaves the version alone', async () => {
  const [root_dir] = await treeMake()
  const [code, line_li] = await outRun(() =>
    bumpRun(
      root_dir,
      [],
      [
        [OPT_IS_CHECK, true],
        [OPT_TAG, NEW_TAG]
      ],
      async () => {
        throw new Error('--tag asks no channel')
      }
    )
  )
  expect(code).toBe(0)
  const text = line_li.join('\n')
  expect(text).toContain('== version ==')
  expect(text).toContain('== patch ==')
  expect(text).toContain('== args ==')
  expect(text).toContain('upgrade ' + TAG + ' -> ' + NEW_TAG)
  expect((await read(join(root_dir, 'engine', 'chromium.ver'))).trim()).toBe(
    TAG
  )
})

test('a failed version query exits with its own code', async () => {
  const [root_dir] = await treeMake()
  const [code, line_li] = await outRun(() =>
    bumpRun(root_dir, [], [], async () => {
      throw new Error('offline')
    })
  )
  expect(code).toBe(ERR_VER)
  expect(line_li.join('\n')).toContain('no stable version')
  expect((await read(join(root_dir, 'engine', 'chromium.ver'))).trim()).toBe(
    TAG
  )
})

test('a tag that is not four numbers and a conflicting mode are argument errors', async () => {
  const [root_dir] = await treeMake()
  expect(
    (await outRun(() => bumpRun(root_dir, [], [[OPT_TAG, '161.0']])))[0]
  ).toBe(ERR_ARGS)
  expect(
    (
      await outRun(() =>
        bumpRun(
          root_dir,
          [],
          [
            [OPT_IS_CHECK, true],
            [OPT_IS_SYNC, true]
          ]
        )
      )
    )[0]
  ).toBe(ERR_ARGS)
})

test('--strict turns a drifted rule into exit 4', async () => {
  const [root_dir] = await treeMake()
  await write(join(root_dir, 'engine', 'src', 'BUILD.gn'), 'nothing\n')
  const rule_li = [
      {
        id: 'gone',
        file: 'BUILD.gn',
        op: OP_REPLACE,
        anchor: 'missing()',
        with: 'x'
      }
    ],
    [code, line_li] = await outRun(() =>
      bumpRun(root_dir, rule_li, [
        [OPT_TAG, TAG],
        [OPT_IS_STRICT, true]
      ])
    )
  expect(code).toBe(ERR_DRIFT)
  expect(line_li.join('\n')).toContain('~ 0.00 line 1 | nothing')
})

test('--strict turns unread arguments into exit 5, the default only warns', async () => {
  const [root_dir] = await treeMake()
  const [loose_code, loose_li] = await outRun(() =>
    bumpRun(root_dir, [], [[OPT_TAG, TAG]])
  )
  expect(loose_code).toBe(0)
  expect(loose_li.join('\n')).toContain('! arg never read upstream')
  const [strict_code] = await outRun(() =>
    bumpRun(
      root_dir,
      [],
      [
        [OPT_TAG, TAG],
        [OPT_IS_STRICT, true]
      ]
    )
  )
  expect(strict_code).toBe(ERR_ARG)
})

test('a candidate is the line upstream moved the anchor to', () => {
  const text = ['deps = [', '  "//base:base"', ']', ''].join('\n'),
    anchor = '  "//base:base_perftests",',
    cand_li = candLi(text, anchor)
  expect(cand_li[0]).toEqual([2, 0.5, '  "//base:base"'])
  // A regex anchor matches by its pattern text.
  expect(candLi(text, /"\/\/base:base_perftests"/)[0][CAND_LINE]).toBe(2)
  // A multi-line anchor moved by one line still finds its window.
  const multi = ['head', 'if (is_x) {', '  body', '}', 'tail'].join('\n'),
    [line, score] = candLi(multi, 'if (is_upstream) {\n  body')[0]
  expect(line).toBe(2)
  expect(score).toBeCloseTo(0.5)
})

test('a missing anchor and a wrong hit count drift, the report names candidates', async () => {
  const rule = {
    id: 'base_dep',
    file: 'BUILD.gn',
    op: OP_REPLACE,
    anchor: '  "//base:base_perftests",',
    with: '  "//base:base",'
  }
  expect(ruleState('x', rule, undefined, false).state).toBe(ST_DRIFT)
  expect(
    ruleState('a\na', { ...rule, anchor: 'a' }, undefined, false).state
  ).toBe(ST_DRIFT)
  const base = await tmpMake(),
    root_dir = join(base, 'src'),
    embed_dir = join(base, 'patch')
  await mkdir(root_dir)
  await mkdir(embed_dir)
  await write(
    join(root_dir, 'BUILD.gn'),
    ['deps = [', '  "//base:base"', ']', ''].join('\n')
  )
  const [code, line_li] = await patchCheck(
      [rule],
      root_dir,
      embed_dir,
      join(base, 'state.json')
    ),
    text = line_li.join('\n')
  expect(code).toBe(PATCH_DRIFT)
  expect(text).toContain('base_dep BUILD.gn')
  expect(text).toContain('~ 0.50 line 2 |   "//base:base"')
  expect(
    reportLi([
      {
        rule,
        state: ST_DRIFT,
        text: 'x',
        hit_li: [],
        reason: 'anchor not found',
        cand_li: [[7, 0.75, 'line']]
      }
    ])
  ).toContain('  ~ 0.75 line 7 | line')
})

test('the upstream diff lists only the files the patches cover', async () => {
  const base = await tmpMake(),
    src_dir = join(base, 'src'),
    state_path = join(base, 'patch_state.json'),
    git = gitOf(src_dir)
  await mkdir(src_dir)
  await git('init', '-q')
  await write(join(src_dir, 'BUILD.gn'), 'root\n')
  await write(join(src_dir, 'content.gn'), 'content\n')
  await write(join(src_dir, 'other.gn'), 'other\n')
  await git('add', '-A')
  await git('commit', '-q', '-m', 'old')
  await git('tag', OLD_TAG)
  // A diff after the tag in all three files, two of them patched.
  await write(join(src_dir, 'BUILD.gn'), 'root-new\n')
  await write(join(src_dir, 'content.gn'), 'content-new\n')
  await write(join(src_dir, 'other.gn'), 'other-new\n')
  await git('commit', '-q', '-a', '-m', 'new')
  await write(
    state_path,
    JSON.stringify({
      tag: OLD_TAG,
      rule_map: { r1: { file: 'content.gn', before: 'x', after: 'y' } }
    })
  )
  const rule_li = [{ id: 'r2', file: 'BUILD.gn', op: OP_REPLACE }],
    [code, line_li] = await upstreamDiff(
      rule_li,
      src_dir,
      state_path,
      OLD_TAG,
      false
    ),
    text = line_li.join('\n')
  expect(code).toBe(0)
  expect(text).toContain('BUILD.gn')
  expect(text).toContain('content.gn')
  expect(text).not.toContain('other.gn')
  expect(text).toContain('patched files 2')
  const [full_code, full_li] = await upstreamDiff(
    rule_li,
    src_dir,
    state_path,
    OLD_TAG,
    true
  )
  expect(full_code).toBe(0)
  expect(full_li.join('\n')).toContain('+root-new')
  // A tag the tree does not have fails the command, it does not guess.
  const [bad_code, bad_li] = await upstreamDiff(
    rule_li,
    src_dir,
    state_path,
    '1.2.3.4',
    false
  )
  expect(bad_code).toBe(ERR_UPSTREAM)
  expect(bad_li[0]).toContain('✗ [' + ERR_UPSTREAM + ']')
})

test('an argument no build file reads is reported, the read one is not', async () => {
  const base = await tmpMake(),
    src_dir = join(base, 'src'),
    feature_li = [
      { feature: 'on', arg_li: [{ name: 'read_arg' }] },
      { feature: 'dead', arg_li: [{ name: 'dead_arg' }, { name: 'read_arg' }] }
    ]
  await mkdir(join(src_dir, 'build'), { recursive: true })
  await write(join(src_dir, 'build', 'args.gni'), 'read_arg = true\n')
  const name_li = argNameLi(feature_li, []),
    read_set = await argReadSet(src_dir, name_li),
    unread_li = argUnreadLi(feature_li, [], read_set),
    warn_li = argWarnLi(unread_li)
  expect(name_li).toEqual(['read_arg', 'dead_arg'])
  expect(unread_li).toEqual([['dead', ['dead_arg']]])
  expect(warn_li).toEqual(['! arg never read upstream: dead: dead_arg'])
  // An implication names a feature the table already listed: one entry.
  expect(
    argNameLi(feature_li, [{ feature: 'on', arg_li: [{ name: 'read_arg' }] }])
  ).toEqual(['read_arg', 'dead_arg'])
})

test('the argument check is skipped without a source tree', async () => {
  const base = await tmpMake(),
    root_dir = join(base, 'root')
  await mkdir(join(root_dir, 'engine'), { recursive: true })
  await write(join(root_dir, 'engine', 'chromium.ver'), TAG + '\n')
  const [code, line_li] = await outRun(() =>
    bumpRun(root_dir, [], [[OPT_TAG, TAG]])
  )
  expect(code).toBe(0)
  expect(line_li.join('\n')).toContain('args: skipped, no source tree')
})

test('--build runs the four presets in order', async () => {
  const [root_dir, base] = await treeMake(),
    log_path = await bunFake(base)
  const [code] = await outRun(() =>
    bumpRun(
      root_dir,
      [],
      [
        [OPT_TAG, TAG],
        [OPT_IS_BUILD, true]
      ]
    )
  )
  expect(code).toBe(0)
  expect((await read(log_path)).trim().split('\n')).toEqual([
    'script/build.js --features preset-minimal',
    'script/build.js --features preset-standard',
    'script/build.js --features preset-full',
    'script/build.js --features preset-full,jit'
  ])
})

test('--build stops at the first preset that fails', async () => {
  const [root_dir, base] = await treeMake(),
    log_path = await bunFake(base, 'preset-full')
  const [code] = await outRun(() =>
    bumpRun(
      root_dir,
      [],
      [
        [OPT_TAG, TAG],
        [OPT_IS_BUILD, true]
      ]
    )
  )
  expect(code).toBe(ERR_BUILD)
  expect((await read(log_path)).trim().split('\n')).toHaveLength(3)
})

test('the sync of the bump pins refs/tags/<ver>', () => {
  const [[title, dir, cmd_li]] = stepLi(TAG, true)
  expect(title).toBe('fetch the tag')
  expect(dir).toBe('src')
  expect(cmd_li).toEqual([
    [
      'git',
      'fetch',
      '--depth=1',
      '--force',
      'origin',
      '+refs/tags/' + TAG + ':refs/tags/' + TAG
    ],
    ['git', 'checkout', '--detach', '--force', 'refs/tags/' + TAG]
  ])
  // The remote of the line replaces origin in the fetch only.
  expect(stepLi(TAG, true, GITHUB)[0][2][0]).toEqual([
    'git',
    'fetch',
    '--depth=1',
    '--force',
    GITHUB,
    '+refs/tags/' + TAG + ':refs/tags/' + TAG
  ])
})

test('the sync of the bump fetches the tag from the remote of the line', async () => {
  const [root_dir, base] = await treeMake(),
    bin_dir = join(base, 'bin'),
    depot_dir = join(root_dir, 'engine', 'src', 'third_party', 'depot_tools')
  await mkdir(bin_dir)
  await mkdir(depot_dir, { recursive: true })
  // A git that fails on the first step names the fetch of the bump in its
  // error, a gclient the run finds in the tree.
  await write(join(bin_dir, 'git'), '#!/bin/sh\nexit 128\n')
  await chmod(join(bin_dir, 'git'), 0o755)
  await write(join(depot_dir, 'gclient'), '#!/bin/sh\nexit 0\n')
  await chmod(join(depot_dir, 'gclient'), 0o755)
  process.env.PATH = bin_dir + ':' + process.env.PATH
  const [code, line_li] = await outRun(() =>
    bumpRun(
      root_dir,
      [],
      [
        [OPT_TAG, TAG],
        [OPT_IS_SYNC, true],
        [OPT_REMOTE, GITHUB]
      ]
    )
  )
  expect(code).toBe(ERR_SYNC)
  expect(line_li.join('\n')).toContain(
    'git fetch --depth=1 --force ' + GITHUB + ' +refs/tags/' + TAG
  )
  // Without --remote the fetch stays on origin of the tree.
  const [, origin_li] = await outRun(() =>
    bumpRun(
      root_dir,
      [],
      [
        [OPT_TAG, TAG],
        [OPT_IS_SYNC, true]
      ]
    )
  )
  expect(origin_li.join('\n')).toContain(
    'git fetch --depth=1 --force origin +refs/tags/' + TAG
  )
})

test('--skip-cipd and --dry-run reach the plan of the sync and pin nothing', async () => {
  const [root_dir] = await treeMake()
  const [code, line_li] = await outRun(() =>
    bumpRun(
      root_dir,
      [],
      [
        [OPT_TAG, TAG],
        [OPT_IS_SYNC, true],
        [OPT_SKIP_CIPD, true],
        [OPT_IS_DRY, true]
      ]
    )
  )
  expect(code).toBe(0)
  const text = line_li.join('\n')
  // The sync step carries --ignore-dep-type cipd, the prefetch says what it
  // would do, and the tree the plan runs on stays as it is.
  expect(text).toContain('--ignore-dep-type cipd')
  expect(text).toContain('== prefetch ==')
  expect(text).toContain(
    'no DEPS at src yet, gclient brings the tree on its own'
  )
  expect((await read(join(root_dir, 'engine', 'chromium.ver'))).trim()).toBe(
    TAG
  )
})
