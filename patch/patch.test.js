import { existsSync } from 'node:fs'
import { chmod, mkdir, mkdtemp, readFile, rm } from 'node:fs/promises'
import { dirname, join, resolve } from 'node:path'
import { afterEach, expect, test } from 'bun:test'
import read from '@1-/read'
import write from '@3-/write'
import {
  OP_ADD,
  OP_INSERT_AFTER,
  OP_INSERT_BEFORE,
  OP_REMOVE,
  OP_REMOVE_FILE,
  OP_REPLACE,
  OP_WRAP_GUARD,
  ST_DONE,
  ST_DRIFT,
  ST_NONE,
  sha
} from './lib/ruleApply.js'
import { ERR_RULE, ruleCheck, ruleLi } from './lib/ruleRegistry.js'
import {
  ERR_DRIFT,
  ERR_MIXED,
  patchApply,
  patchCheck,
  patchPlan,
  patchRevert
} from '../patch.js'
import cmdRun from '../tool/lib/cmdRun.js'

const ROOT = resolve(import.meta.dirname, '..'),
  tmp_li = [],
  // One include block and two functions.
  CC = [
    '#include "a.h"',
    '#include "b.h"',
    '',
    'int legacy() { return 1; }',
    'int keep() { return 2; }',
    ''
  ].join('\n'),
  GN = [
    'source_set("x") {',
    '  sources = [ "a.cc" ]',
    '  deps = [ "//skia" ]',
    '}',
    ''
  ].join('\n'),
  GN_GUARDED = [
    'source_set("x") {',
    '  sources = [ "a.cc" ]',
    '  if (blink_wv_webgl) {',
    '    deps = [ "//skia" ]',
    '  }',
    '}',
    ''
  ].join('\n'),
  addInclude = {
    id: 'x_add_include',
    file: 'x.cc',
    anchor: '#include "b.h"\n',
    op: OP_INSERT_AFTER,
    with: '#include "blink_wv.h"\n'
  },
  gnGuard = {
    id: 'gn_guard_deps',
    file: 'BUILD.gn',
    anchor: '  deps = [ "//skia" ]\n',
    op: OP_WRAP_GUARD,
    guard: 'blink_wv_webgl'
  },
  // The root build file of upstream, cut down to the lines the rules
  // anchor on.
  ROOT_GN = [
    'group("gn_all") {',
    '  testonly = true',
    '',
    '  if (is_cronet_build) {',
    '    if (is_android) {',
    '      deps = [ "//components/cronet/android:cronet_package_android" ]',
    '    } else {',
    '      deps = []',
    '    }',
    '  } else {',
    '    deps = [',
    '      "//base:base_perftests",',
    '    ]',
    '    deps += root_extra_deps',
    '  }',
    '}',
    '',
    'if (toolkit_views) {',
    '  group("views_examples") {',
    '    testonly = true',
    '  }',
    '}',
    '',
    'if (enable_remoting && ((is_linux && ozone_platform_x11) ||',
    '                        ((is_chromeos || is_win) && !use_ozone))) {',
    '  group("traffic_annotation_auditor_dependencies") {',
    '    deps = [ "//chrome" ]',
    '  }',
    '}',
    '',
    'if (is_chromeos) {',
    '  group("traffic_annotation_auditor_dependencies") {',
    '    deps = [ "//chrome" ]',
    '  }',
    '}',
    '',
    'if (is_android && !is_cronet_build) {',
    '  # On CQ, run the Traffic Annotation Auditor when a change affects one of these',
    '  # targets.',
    '  group("traffic_annotation_auditor_dependencies") {',
    '    deps = [ "//chrome/android:chrome_public_apk" ]',
    '  }',
    '}',
    '',
    'if (is_mac) {',
    '  # On CQ, run the Traffic Annotation Auditor when a change affects one of these',
    '  # targets.',
    '  group("traffic_annotation_auditor_dependencies") {',
    '    deps = [ "//chrome" ]',
    '  }',
    '}',
    '',
    'if (is_win) {',
    '  group("chrome_official_builder_no_unittests") {',
    '    deps = [ "//chrome" ]',
    '  }',
    '}',
    '',
    'if (is_chromeos) {',
    '  # This group is used to collect minimal targets used when verifying a new',
    '  # version of Chrome for Chrome OS for all group:mainline non-informational',
    '  # tast tests.',
    '  group("chromiumos_preflight_minimal") {',
    '    testonly = true',
    '  }',
    '}',
    '',
    'if (use_blink && !is_cronet_build) {',
    '  group("chromedriver_group") {',
    '    testonly = true',
    '  }',
    '}',
    '',
    'group("chromium_builder_perf") {',
    '  testonly = true',
    '',
    '  if (!is_ios && !is_android && !is_castos && !is_cronet_build) {',
    '    data_deps = [',
    '      "//components/tracing:tracing_perftests",',
    '    ]',
    '  }',
    '}',
    '',
    'if (!is_ios && !is_android && !is_castos && !is_cronet_build) {',
    '  group("blackbox_fuzzing_targets") {',
    '    testonly = true',
    '  }',
    '}',
    '',
    'if (is_android && !is_cronet_build) {',
    '  group("optimize_gn_gen") {',
    '    deps = [ "//chrome/android:chrome_public_apk" ]',
    '  }',
    '}',
    '',
    'if (is_chromeos && enable_js_type_check) {',
    '  group("webui_closure_compile") {',
    '    testonly = true',
    '  }',
    '}',
    '',
    'group("all_rust") {',
    '  testonly = true',
    '}',
    ''
  ].join('\n'),
  // A source tree of two files beside an empty embed directory.
  setup = async () => {
    const base = await mkdtemp('/tmp/blink-patch-')
    tmp_li.push(base)
    const root_dir = join(base, 'src'),
      embed_dir = join(base, 'embed')
    await mkdir(root_dir)
    await Promise.all([
      write(join(root_dir, 'x.cc'), CC),
      write(join(root_dir, 'BUILD.gn'), GN)
    ])
    return { base, root_dir, embed_dir, state_path: join(base, 'state.json') }
  },
  // Puts the source tree under git, as a checkout of a Chromium tag is,
  // and returns a runner that fails the test on a git error.
  gitInit = async (root_dir) => {
    const git = async (...arg_li) => {
      const [code, out] = await cmdRun(
        [
          'git',
          '-c',
          'user.name=t',
          '-c',
          'user.email=t@t',
          '-c',
          'commit.gpgsign=false',
          ...arg_li
        ],
        root_dir
      )
      expect([arg_li[0], out]).toEqual([
        arg_li[0],
        expect.not.stringContaining('fatal')
      ])
      return code
    }
    await git('init', '-q')
    await git('add', '-A')
    await git('commit', '-q', '-m', 'init')
    return git
  },
  stateOf = async (state_path) => JSON.parse(await read(state_path)),
  stateLi = (plan) => plan.item_li.map((item) => item.state),
  idStateLi = (plan) => plan.item_li.map((item) => [item.rule.id, item.state]),
  cli = (arg_li, cwd = ROOT) =>
    cmdRun([process.execPath, 'patch.js', ...arg_li], cwd)

afterEach(async () => {
  for (const base of tmp_li) await rm(base, { recursive: true, force: true })
  tmp_li.length = 0
})

test('apply patches the exact hit, chains the records and writes nothing twice', async () => {
  const { root_dir, embed_dir, state_path } = await setup(),
    rule_li = [
      addInclude,
      {
        id: 'x_drop_legacy',
        file: 'x.cc',
        anchor: 'int legacy() { return 1; }\n',
        op: OP_REMOVE
      }
    ],
    once = CC.replace(
      '#include "b.h"\n',
      '#include "b.h"\n#include "blink_wv.h"\n'
    ),
    twice = once.replace('int legacy() { return 1; }\n', ''),
    [code, plan] = await patchApply(
      rule_li,
      root_dir,
      embed_dir,
      state_path,
      '161.0.8207.0'
    )
  expect([code, stateLi(plan)]).toEqual([0, [ST_NONE, ST_NONE]])
  expect(await read(join(root_dir, 'x.cc'))).toBe(twice)
  // The second rule saw the file as the first rule left it.
  expect(await stateOf(state_path)).toEqual({
    tag: '161.0.8207.0',
    rule_map: {
      x_add_include: { file: 'x.cc', before: sha(CC), after: sha(once) },
      x_drop_legacy: { file: 'x.cc', before: sha(once), after: sha(twice) }
    }
  })
  // A read-only tree proves the second run writes nothing at all.
  await Promise.all([
    chmod(join(root_dir, 'x.cc'), 0o444),
    chmod(join(state_path), 0o444)
  ])
  const again = await patchApply(
    rule_li,
    root_dir,
    embed_dir,
    state_path,
    '161.0.8207.0'
  )
  expect([again[0], stateLi(again[1])]).toEqual([0, [ST_DONE, ST_DONE]])
  expect(await patchCheck(rule_li, root_dir, embed_dir, state_path)).toEqual([
    0,
    ['patch: 2 rules, unapplied 0, applied 2']
  ])
})

test('a missing anchor or a wrong hit count drifts and prints the context', async () => {
  const { root_dir, embed_dir, state_path } = await setup(),
    rule_li = [
      {
        id: 'x_missing',
        file: 'x.cc',
        anchor: 'int gone() {}\n',
        op: OP_REMOVE
      },
      { id: 'x_twice', file: 'x.cc', anchor: /^int /gm, op: OP_REMOVE }
    ],
    [code, line_li] = await patchCheck(rule_li, root_dir, embed_dir, state_path)
  expect(code).toBe(ERR_DRIFT)
  expect(line_li).toEqual([
    '✗ [3] x_missing x.cc',
    '  anchor "int gone() {}\\n"',
    '  anchor not found',
    '✗ [3] x_twice x.cc',
    '  anchor /^int /gm',
    '  expect 1, hit 2',
    '    1 | #include "a.h"',
    '    2 | #include "b.h"',
    '    3 | ',
    '  > 4 | int legacy() { return 1; }',
    '    5 | int keep() { return 2; }',
    '    6 | ',
    '    2 | #include "b.h"',
    '    3 | ',
    '    4 | int legacy() { return 1; }',
    '  > 5 | int keep() { return 2; }',
    '    6 | '
  ])
  const [apply_code] = await patchApply(
    rule_li,
    root_dir,
    embed_dir,
    state_path,
    ''
  )
  expect([
    apply_code,
    await read(join(root_dir, 'x.cc')),
    existsSync(state_path)
  ]).toEqual([ERR_DRIFT, CC, false])
})

test('every op patches its hit and records what it did', async () => {
  const { root_dir, embed_dir, state_path } = await setup(),
    rule_li = [
      {
        id: 'x_replace',
        file: 'x.cc',
        anchor: 'return 2;',
        op: OP_REPLACE,
        with: 'return blink_wv::two();'
      },
      {
        id: 'x_first_include',
        file: 'x.cc',
        anchor: '#include "a.h"\n',
        op: OP_INSERT_BEFORE,
        with: '#include "basefirst.h"\n'
      },
      gnGuard,
      { id: 'x_add', file: 'new/added.cc', op: OP_ADD },
      { id: 'x_rm_pydeps', file: 'x.pydeps', op: OP_REMOVE_FILE, force: true }
    ]
  await Promise.all([
    write(join(embed_dir, 'new/added.cc'), 'int added() {}\n'),
    write(join(root_dir, 'x.pydeps'), '{}')
  ])
  const [code, plan] = await patchApply(
    rule_li,
    root_dir,
    embed_dir,
    state_path,
    ''
  )
  expect([code, stateLi(plan)]).toEqual([
    0,
    [ST_NONE, ST_NONE, ST_NONE, ST_NONE, ST_NONE]
  ])
  expect(await read(join(root_dir, 'x.cc'))).toBe(
    '#include "basefirst.h"\n#include "a.h"\n#include "b.h"\n\nint legacy() { return 1; }\nint keep() { return blink_wv::two(); }\n'
  )
  expect(await read(join(root_dir, 'BUILD.gn'))).toBe(GN_GUARDED)
  expect(await read(join(root_dir, 'new/added.cc'))).toBe('int added() {}\n')
  expect(existsSync(join(root_dir, 'x.pydeps'))).toBe(false)
  const { rule_map } = await stateOf(state_path)
  expect([rule_map.x_add, rule_map.x_rm_pydeps]).toEqual([
    { file: 'new/added.cc', before: null, after: sha('int added() {}\n') },
    { file: 'x.pydeps', before: sha('{}'), after: null }
  ])
})

test('wrapGuard picks the syntax from the file extension and wraps whole lines', async () => {
  const { root_dir, embed_dir, state_path } = await setup(),
    // A fragment anchor still wraps the statement it sits in.
    rule_li = [
      {
        id: 'x_guard_legacy',
        file: 'x.cc',
        anchor: 'int legacy() { return 1; }\n',
        op: OP_WRAP_GUARD,
        guard: 'BUILDFLAG(BLINK_WV_LEGACY)'
      },
      { ...gnGuard, anchor: '"//skia"' },
      {
        id: 'y_guard_method',
        file: 'y.cc',
        anchor: '  int legacy();\n',
        op: OP_WRAP_GUARD,
        guard: 'BUILDFLAG(BLINK_WV_LEGACY)'
      }
    ]
  await write(join(root_dir, 'y.cc'), 'class Foo {\n  int legacy();\n};\n')
  const [code, plan] = await patchApply(
    rule_li,
    root_dir,
    embed_dir,
    state_path,
    ''
  )
  expect(code).toBe(0)
  expect(await read(join(root_dir, 'x.cc'))).toBe(
    '#include "a.h"\n#include "b.h"\n\n#if BUILDFLAG(BLINK_WV_LEGACY)\nint legacy() { return 1; }\n#endif\nint keep() { return 2; }\n'
  )
  expect(await read(join(root_dir, 'BUILD.gn'))).toBe(GN_GUARDED)
  expect(await read(join(root_dir, 'y.cc'))).toBe(
    'class Foo {\n  #if BUILDFLAG(BLINK_WV_LEGACY)\n  int legacy();\n  #endif\n};\n'
  )
  // The anchor outlives its guard, so the guard itself is the marker.
  expect(
    idStateLi(
      await patchPlan(rule_li, root_dir, embed_dir, await stateOf(state_path))
    )
  ).toEqual([
    ['x_guard_legacy', ST_DONE],
    ['gn_guard_deps', ST_DONE],
    ['y_guard_method', ST_DONE]
  ])
})

test('a rule anchors on what an earlier rule wrote into the same file', async () => {
  const { root_dir, embed_dir, state_path } = await setup(),
    rule_li = [
      addInclude,
      {
        id: 'x_define',
        file: 'x.cc',
        anchor: '#include "blink_wv.h"\n',
        op: OP_INSERT_AFTER,
        with: '#define BLINK_WV 1\n'
      }
    ]
  // On disk the second anchor is nowhere, in the plan it is right there.
  expect(
    stateLi(
      await patchPlan(rule_li, root_dir, embed_dir, { tag: '', rule_map: {} })
    )
  ).toEqual([ST_NONE, ST_NONE])
  const [code] = await patchApply(rule_li, root_dir, embed_dir, state_path, '')
  expect(code).toBe(0)
  expect(await read(join(root_dir, 'x.cc'))).toBe(
    CC.replace(
      '#include "b.h"\n',
      '#include "b.h"\n#include "blink_wv.h"\n#define BLINK_WV 1\n'
    )
  )
})

test('one drift leaves the whole tree untouched', async () => {
  const { root_dir, embed_dir, state_path } = await setup(),
    [code, plan] = await patchApply(
      [
        addInclude,
        { id: 'gn_missing', file: 'BUILD.gn', anchor: 'nope', op: OP_REMOVE }
      ],
      root_dir,
      embed_dir,
      state_path,
      ''
    )
  expect([code, stateLi(plan)]).toEqual([ERR_DRIFT, [ST_NONE, ST_DRIFT]])
  expect([await read(join(root_dir, 'x.cc')), existsSync(state_path)]).toEqual([
    CC,
    false
  ])
})

test('revert restores the files of git and deletes the added ones', async () => {
  const { root_dir, embed_dir, state_path } = await setup()
  await gitInit(root_dir)
  await write(join(embed_dir, 'new/added.cc'), 'int added() {}\n')
  const rule_li = [
    addInclude,
    { id: 'x_add', file: 'new/added.cc', op: OP_ADD },
    gnGuard
  ]
  await patchApply(rule_li, root_dir, embed_dir, state_path, '')
  expect(await patchRevert(root_dir, state_path)).toEqual([
    0,
    ['x.cc', 'new/added.cc', 'BUILD.gn']
  ])
  expect([
    await read(join(root_dir, 'x.cc')),
    await read(join(root_dir, 'BUILD.gn')),
    existsSync(join(root_dir, 'new/added.cc')),
    existsSync(state_path)
  ]).toEqual([CC, GN, false, false])
  // Without a state file there is nothing left to revert.
  expect(await patchRevert(root_dir, state_path)).toEqual([0, []])
})

test('revert checks a file out in the git repo that carries it', async () => {
  const { root_dir, embed_dir, state_path } = await setup()
  await gitInit(root_dir)
  // A DEPS checkout is a git repo of its own inside the tree, unknown to the
  // outer one: the checkout has to run there.
  const v8_dir = join(root_dir, 'v8'),
    rule = { ...gnGuard, id: 'v8_guard_deps', file: 'v8/BUILD.gn' }
  await mkdir(v8_dir)
  await write(join(v8_dir, 'BUILD.gn'), GN)
  await gitInit(v8_dir)
  const [code] = await patchApply([rule], root_dir, embed_dir, state_path, '')
  expect(code).toBe(0)
  expect(await patchRevert(root_dir, state_path)).toEqual([0, ['v8/BUILD.gn']])
  expect(await read(join(v8_dir, 'BUILD.gn'))).toBe(GN)
})

test('ruleCheck refuses a malformed rule and a build file without force', () => {
  const remove = (id, extra) => ({
    id,
    file: 'x.cc',
    anchor: 'a',
    op: OP_REMOVE,
    ...extra
  })
  expect(
    ruleCheck([
      { id: 'rm_gn', file: 'BUILD.gn', op: OP_REMOVE_FILE },
      { id: 'rm_gn', file: 'a.pydeps', op: OP_REMOVE_FILE, force: true },
      remove('badId'),
      remove('escape', { file: '../x.cc' }),
      remove('no_op', { op: 99 }),
      remove('no_with', { op: OP_REPLACE, with: undefined }),
      remove('no_anchor', { anchor: undefined }),
      remove('bad_expect', { expect: 0 }),
      { ...gnGuard, id: 'gn_guard' },
      { id: 'add_late', file: 'x.cc', op: OP_ADD }
    ])
  ).toEqual([
    [ERR_RULE, 'rm_gn', 'refuses a build file, set force: true to remove it'],
    [ERR_RULE, 'rm_gn', 'duplicate id'],
    [ERR_RULE, 'badId', 'id must be snake_case'],
    [ERR_RULE, 'escape', 'file must be a path inside the source tree'],
    [ERR_RULE, 'no_op', 'unknown op 99'],
    [ERR_RULE, 'no_with', 'op needs `with` text'],
    [ERR_RULE, 'no_anchor', 'anchor must be a non-empty string or a regex'],
    [ERR_RULE, 'bad_expect', 'expect must be a positive integer'],
    [ERR_RULE, 'add_late', 'add must be the first rule of its file']
  ])
})

test('after an upgrade a rule is judged by its anchor or by what it left', async () => {
  const { root_dir, embed_dir, state_path } = await setup()
  await gitInit(root_dir)
  const rule_li = [
      {
        id: 'x_replace',
        file: 'x.cc',
        anchor: 'int legacy() { return 1; }',
        op: OP_REPLACE,
        with: 'int legacy() { return blink_wv::one(); }'
      },
      addInclude,
      {
        id: 'x_guard_keep',
        file: 'x.cc',
        anchor: 'int keep() { return 2; }\n',
        op: OP_WRAP_GUARD,
        guard: 'BUILDFLAG(BLINK_WV_KEEP)'
      },
      { ...gnGuard, op: OP_REMOVE }
    ],
    [code] = await patchApply(
      rule_li,
      root_dir,
      embed_dir,
      state_path,
      '160.0.0.0'
    ),
    state = await stateOf(state_path)
  expect(code).toBe(0)
  // The tree kept its patches, the state file did not come along.
  await rm(state_path)
  expect(
    idStateLi(
      await patchPlan(rule_li, root_dir, embed_dir, { tag: '', rule_map: {} })
    )
  ).toEqual([
    ['x_replace', ST_DONE],
    ['x_add_include', ST_DONE],
    ['x_guard_keep', ST_DONE],
    ['gn_guard_deps', ST_DONE]
  ])
  // A new source carries the state of the old one: every anchor is back.
  await Promise.all([
    write(join(root_dir, 'x.cc'), '// 161\n' + CC),
    write(join(root_dir, 'BUILD.gn'), GN)
  ])
  expect(
    idStateLi(await patchPlan(rule_li, root_dir, embed_dir, state))
  ).toEqual([
    ['x_replace', ST_NONE],
    ['x_add_include', ST_NONE],
    ['x_guard_keep', ST_NONE],
    ['gn_guard_deps', ST_NONE]
  ])
  // Half of the hits carry the patch already: neither state is true.
  await write(
    join(root_dir, 'x.cc'),
    CC.replace('int keep()', '// marked\nint keep()')
  )
  const [, plan] = await patchApply(
    [
      {
        id: 'x_mark',
        file: 'x.cc',
        anchor: /^int /gm,
        op: OP_INSERT_BEFORE,
        with: '// marked\n',
        expect: 2
      }
    ],
    root_dir,
    embed_dir,
    state_path,
    ''
  )
  expect([stateLi(plan), plan.item_li[0].reason]).toEqual([
    [ST_DRIFT],
    'patched at some hits only'
  ])
})

test('a clean file without the anchor is a drift', async () => {
  const { root_dir, embed_dir, state_path } = await setup(),
    git = await gitInit(root_dir),
    rule_li = [
      {
        id: 'x_drop_legacy',
        file: 'x.cc',
        anchor: 'int legacy() { return 1; }\n',
        op: OP_REMOVE
      }
    ]
  await patchApply(rule_li, root_dir, embed_dir, state_path, '160.0.0.0')
  // The new tag renamed the function: git sees a clean tree, so the rule
  // was never applied to it and the source moved under the anchor.
  await write(
    join(root_dir, 'x.cc'),
    CC.replace('int legacy()', 'int legacy_old()')
  )
  await git('add', '-A')
  await git('commit', '-q', '-m', 'new tag')
  const plan = await patchPlan(
    rule_li,
    root_dir,
    embed_dir,
    await stateOf(state_path)
  )
  expect([stateLi(plan), plan.item_li[0].reason]).toEqual([
    [ST_DRIFT],
    'anchor not found'
  ])
})

test('check refuses a half patched tree while apply finishes it', async () => {
  const { root_dir, embed_dir, state_path } = await setup()
  await patchApply([addInclude], root_dir, embed_dir, state_path, '')
  const first = (await stateOf(state_path)).rule_map
  expect(
    await patchCheck([addInclude, gnGuard], root_dir, embed_dir, state_path)
  ).toEqual([ERR_MIXED, ['✗ [4] applied 1, unapplied 1: gn_guard_deps']])
  const [code, plan] = await patchApply(
    [addInclude, gnGuard],
    root_dir,
    embed_dir,
    state_path,
    ''
  )
  expect([code, idStateLi(plan)]).toEqual([
    0,
    [
      ['x_add_include', ST_DONE],
      ['gn_guard_deps', ST_NONE]
    ]
  ])
  // The record of the rule that was already applied is left as it was.
  expect((await stateOf(state_path)).rule_map.x_add_include).toEqual(
    first.x_add_include
  )
})

test('an added file follows its template and refuses a file that is not ours', async () => {
  const { root_dir, embed_dir, state_path } = await setup(),
    rule_li = [{ id: 'x_add', file: 'added.cc', op: OP_ADD }],
    template = join(embed_dir, 'added.cc')
  await write(template, 'int v1() {}\n')
  await patchApply(rule_li, root_dir, embed_dir, state_path, '')
  expect(
    stateLi(
      await patchPlan(rule_li, root_dir, embed_dir, await stateOf(state_path))
    )
  ).toEqual([ST_DONE])
  // The template moved on: the file it wrote is replaced.
  await write(template, 'int v2() {}\n')
  expect(
    stateLi(
      await patchPlan(rule_li, root_dir, embed_dir, await stateOf(state_path))
    )
  ).toEqual([ST_NONE])
  await patchApply(rule_li, root_dir, embed_dir, state_path, '')
  expect(await read(join(root_dir, 'added.cc'))).toBe('int v2() {}\n')
  // A file of another origin is not overwritten.
  await write(join(root_dir, 'added.cc'), 'int upstream() {}\n')
  const plan = await patchPlan(
    rule_li,
    root_dir,
    embed_dir,
    await stateOf(state_path)
  )
  expect([stateLi(plan), plan.item_li[0].reason]).toEqual([
    [ST_DRIFT],
    'exists and differs from embed/patch/added.cc'
  ])
})

test('an added file edited by a later rule stays applied', async () => {
  const { root_dir, embed_dir, state_path } = await setup(),
    rule_li = [
      { id: 'x_add', file: 'added.cc', op: OP_ADD },
      {
        id: 'x_version',
        file: 'added.cc',
        anchor: 'return 1;',
        op: OP_REPLACE,
        with: 'return blink_wv::version();'
      }
    ],
    file = join(root_dir, 'added.cc'),
    template = join(embed_dir, 'added.cc'),
    both = (state) => [
      ['x_add', state],
      ['x_version', state]
    ],
    planOf = async (state) =>
      idStateLi(await patchPlan(rule_li, root_dir, embed_dir, state))
  await write(template, 'int version() { return 1; }\n')
  await patchApply(rule_li, root_dir, embed_dir, state_path, '')
  // The file is the template plus the edit: neither fingerprint matches,
  // the applied edit is what marks the add as applied.
  expect([await read(file), await planOf(await stateOf(state_path))]).toEqual([
    'int version() { return blink_wv::version(); }\n',
    both(ST_DONE)
  ])
  // The template moved on: the new one goes over the file and the edit
  // runs on it again.
  await write(template, '// v2\nint version() { return 1; }\n')
  expect(await planOf(await stateOf(state_path))).toEqual(both(ST_NONE))
  await patchApply(rule_li, root_dir, embed_dir, state_path, '')
  expect(await read(file)).toBe(
    '// v2\nint version() { return blink_wv::version(); }\n'
  )
  // The tree kept its patches, the state file did not come along.
  await rm(state_path)
  expect(await planOf({ tag: '', rule_map: {} })).toEqual(both(ST_DONE))
  // A rule that joined the module later: the chain before it is applied.
  const [code, plan] = await patchApply(
    [
      ...rule_li,
      {
        id: 'x_note',
        file: 'added.cc',
        anchor: '// v2\n',
        op: OP_INSERT_AFTER,
        with: '#define NOTE 1\n'
      }
    ],
    root_dir,
    embed_dir,
    state_path,
    ''
  )
  expect([code, stateLi(plan)]).toEqual([0, [ST_DONE, ST_DONE, ST_NONE]])
  expect(await read(file)).toBe(
    '// v2\n#define NOTE 1\nint version() { return blink_wv::version(); }\n'
  )
  // A file of another origin is not ours, even where its anchor is found.
  await write(file, 'int upstream() { return 1; }\n')
  expect(await planOf({ tag: '', rule_map: {} })).toEqual([
    ['x_add', ST_DRIFT],
    ['x_version', ST_NONE]
  ])
})

test('the CLI loads a module, reports and exits with the matching code', async () => {
  const { base, root_dir, embed_dir, state_path } = await setup(),
    module_path = join(base, 'demo.js'),
    run = (...arg_li) =>
      cli([
        '--root',
        root_dir,
        '--state',
        state_path,
        '--embed',
        embed_dir,
        ...arg_li
      ])
  await write(
    module_path,
    "export const rule_li = [{ id: 'x_add_include', file: 'x.cc', anchor: '#include \"b.h\"\\n', op: " +
      OP_INSERT_AFTER +
      ', with: \'#include "blink_wv.h"\\n\' }]\n'
  )
  // The listed module loads as well, so the tree carries its anchors.
  const mount_li = (await import('./buildMount.js')).rule_li,
    mount_n = mount_li.length
  await write(join(root_dir, 'BUILD.gn'), ROOT_GN)
  expect(await run('--check')).toEqual([
    0,
    'patch: ' + mount_n + ' rules, unapplied ' + mount_n + ', applied 0\n'
  ])
  expect(await run('--check', '--module', module_path)).toEqual([
    0,
    'patch: ' +
      (mount_n + 1) +
      ' rules, unapplied ' +
      (mount_n + 1) +
      ', applied 0\n'
  ])
  expect(await run('--apply', '--module', module_path)).toEqual([
    0,
    mount_li.map((rule) => '+ ' + rule.id + '\n').join('') +
      '+ x_add_include\npatch: applied ' +
      (mount_n + 1) +
      ', kept 0\n'
  ])
  expect(await run('--check', '--module', module_path)).toEqual([
    0,
    'patch: ' +
      (mount_n + 1) +
      ' rules, unapplied 0, applied ' +
      (mount_n + 1) +
      '\n'
  ])
  // A drifted module stops the apply before anything is written.
  const drift_path = join(base, 'drift.js')
  await write(
    drift_path,
    "export const rule_li = [{ id: 'gn_missing', file: 'BUILD.gn', anchor: 'nope', op: " +
      OP_REMOVE +
      ' }]\n'
  )
  const [code, out] = await run(
    '--apply',
    '--module',
    module_path,
    '--module',
    drift_path
  )
  expect([
    code,
    out.includes('✗ [3] gn_missing BUILD.gn'),
    out.trim().split('\n').at(-1)
  ]).toEqual([ERR_DRIFT, true, 'patch: nothing applied, 1 drifted'])
  // A malformed module stops before the tree is read.
  const bad_path = join(base, 'bad.js')
  await write(
    bad_path,
    'export const rule_li = [{ id: "Bad", file: "x.cc", op: 99 }]\n'
  )
  expect(await run('--check', '--module', bad_path)).toEqual([
    ERR_RULE,
    '✗ [2] Bad: id must be snake_case\n✗ [2] Bad: unknown op 99\n'
  ])
  expect(await run('--bogus')).toEqual([
    1,
    expect.stringContaining('unknown option: --bogus')
  ])
})

test('the mount module keeps the Chrome groups out of an embedding build', async () => {
  const { root_dir, embed_dir, state_path } = await setup(),
    { rule_li } = await import('./buildMount.js')
  await write(join(root_dir, 'BUILD.gn'), ROOT_GN)
  await gitInit(root_dir)
  const plan = await patchPlan(rule_li, root_dir, embed_dir, {
    tag: '',
    rule_map: {}
  })
  // Every anchor is in the excerpt, exactly once.
  expect(stateLi(plan)).toEqual(rule_li.map(() => ST_NONE))
  const line_li = plan.file_map.get(join(root_dir, 'BUILD.gn')).text.split('\n')
  // Each group takes the switch into its condition, `gn_all` into its else.
  expect(
    line_li.filter((line) => line.includes('root_extra_deps == []'))
  ).toEqual([
    '  } else if (root_extra_deps == []) {',
    'if (toolkit_views && root_extra_deps == []) {',
    '                        ((is_chromeos || is_win) && !use_ozone) && root_extra_deps == [])) {',
    'if (is_chromeos && root_extra_deps == []) {',
    'if (is_android && !is_cronet_build && root_extra_deps == []) {',
    'if (is_mac && root_extra_deps == []) {',
    'if (is_win && root_extra_deps == []) {',
    'if (is_chromeos && root_extra_deps == []) {',
    'if (use_blink && !is_cronet_build && root_extra_deps == []) {',
    '  if (!is_ios && !is_android && !is_castos && !is_cronet_build && root_extra_deps == []) {',
    'if (!is_ios && !is_android && !is_castos && !is_cronet_build && root_extra_deps == []) {',
    'if (is_android && !is_cronet_build && root_extra_deps == []) {',
    'if (is_chromeos && enable_js_type_check && root_extra_deps == []) {'
  ])
  // The one group of the embedding build stands in front of the Rust one,
  // and the original line of `gn_all` is still there.
  expect(
    line_li.slice(line_li.indexOf('if (root_extra_deps != []) {')).slice(0, 7)
  ).toEqual([
    'if (root_extra_deps != []) {',
    '  group("blink_webview_root") {',
    '    deps = root_extra_deps',
    '  }',
    '}',
    '',
    'group("all_rust") {'
  ])
  expect(
    line_li.filter((line) => line === '    deps += root_extra_deps')
  ).toEqual(['    deps += root_extra_deps'])
  // Applied, every rule is found done afterwards.
  const [code] = await patchApply(
    rule_li,
    root_dir,
    embed_dir,
    state_path,
    '161.0.8207.0'
  )
  expect(code).toBe(0)
  expect(await patchCheck(rule_li, root_dir, embed_dir, state_path)).toEqual([
    0,
    ['patch: 14 rules, unapplied 0, applied 14']
  ])
  expect(await patchRevert(root_dir, state_path)).toEqual([0, ['BUILD.gn']])
  expect(await read(join(root_dir, 'BUILD.gn'))).toBe(ROOT_GN)
  // In a synced tree every anchor is there once, or already patched.
  const real = join(ROOT, 'engine/src/BUILD.gn')
  if (!existsSync(real)) return
  const real_plan = await patchPlan(
      rule_li,
      dirname(real),
      join(ROOT, 'embed/patch'),
      { tag: '', rule_map: {} }
    ),
    [first, ...rest_li] = stateLi(real_plan)
  expect([ST_NONE, ST_DONE]).toContain(first)
  expect(rest_li.every((state) => state === first)).toBe(true)
})
