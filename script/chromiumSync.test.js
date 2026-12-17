import { existsSync, statSync } from 'node:fs'
import {
  chmod,
  copyFile,
  mkdir,
  readdir,
  readlink,
  rm,
  symlink
} from 'node:fs/promises'
import { dirname, join } from 'node:path'
import { expect, test } from 'bun:test'
import read from '@1-/read'
import write from '@3-/write'
import cmdRun from '../lib/cmd.js'
import { ROOT } from '../lib/path.js'
import { gitOf, scriptRun, testOf } from '../lib/test.js'
import { ERR_OS, gclientText, stepLi, targetOsLi } from './lib/syncPlan.js'
import {
  BLOB_BATCH,
  DEP_COND,
  DEP_PATH,
  DEP_REV,
  DEP_URL,
  GCS_COND,
  GCS_FILE,
  GCS_OBJECT,
  GCS_PATH,
  GCS_SHA,
  GCS_SIZE,
  blobBatchLi,
  blobsFetchCmd,
  cipdLi,
  curlCmd,
  depsParse,
  depPath,
  gcsLi,
  gcsUrl,
  gitLi,
  missingBlobCmd,
  plainFetchCmd,
  promisorRmLi,
  promisorSetLi,
  treesFetchCmd
} from './lib/syncDeps.js'
import {
  PROXY_KEY_LI,
  PF_CMD,
  PF_OK,
  gcsCondCmd,
  gcsInstallCmd,
  gcsPlanCmd,
  netEnv,
  prefetchRun,
  pull,
  rowsInCondition
} from './lib/syncFetch.js'
import {
  CHROMIUM_GIT,
  ERR_CMD,
  ERR_LINK,
  ERR_NO_GCLIENT,
  ERR_TAG,
  ERR_VER,
  OPT_INIT,
  OPT_IS_DRY,
  OPT_OS,
  OPT_REMOTE,
  OPT_SYNC,
  OPT_TAG,
  gclientFind,
  syncRun,
  tagCheck
} from './lib/syncRun.js'

const tmpMake = testOf('/tmp/web0-sync-'),
  TAG = '161.0.8207.0',
  GITHUB = 'https://github.com/chromium/chromium.git',
  HOST_OS = { darwin: 'mac', linux: 'linux', win32: 'win' }[process.platform],
  TITLE_LI = [
    '[1/5] fetch the tag',
    '[2/5] gclient sync',
    '[3/5] git clean',
    '[4/5] gclient runhooks',
    '[5/5] bootstrap depot_tools'
  ],
  path_backup = process.env.PATH,
  REV_A = 'a'.repeat(40),
  REV_B = 'b'.repeat(40),
  REV_C = 'c'.repeat(40),
  // A DEPS file with a Var() url, a `{var}` url and name, a gcs entry
  // behind a condition of concatenated literals in parentheses, a cipd
  // entry and a conditional git dep.
  DEPS_FIXTURE = [
    'vars = {',
    "  'chromium_git': 'https://chromium.googlesource.com',",
    "  'a_revision': '" + REV_A + "',",
    "  'a_dir': 'example',",
    "  'an_str': Str('2@30.0.1'),",
    '}',
    '',
    'deps = {',
    "  'src/third_party/a': Var('chromium_git') + '/a.git@' + Var('a_revision'),",
    "  'src/third_party/{a_dir}/b': 'https://example.com/{a_dir}/b.git@" +
      REV_B +
      "',",
    "  'src/third_party/tagged': 'https://example.com/t.git@some_tag',",
    "  'src/third_party/cond_a': {",
    "    'url': 'https://example.com/ca.git@" + REV_B + "',",
    "    'condition': 'checkout_ios',",
    '  },',
    "  'src/third_party/gcs': {",
    "    'dep_type': 'gcs',",
    "    'bucket': 'a-bucket',",
    "    'condition': ('host_os == \"mac\" and '",
    "                    'non_git_source'),",
    "    'objects': [",
    '      {',
    "        'object_name': 'Mac/one.tar.xz',",
    "        'sha256sum': 'c0',",
    "        'size_bytes': 640,",
    '      },',
    '      {',
    "        'object_name': 'Mac/two.tar.xz',",
    "        'sha256sum': 'c1',",
    "        'size_bytes': 641,",
    '      },',
    '    ],',
    '  },',
    "  'src/third_party/cipd_tool': {",
    "    'dep_type': 'cipd',",
    "    'packages': [",
    "      { 'package': 'tool/${{platform}}', 'version': 'v1' },",
    '    ],',
    "    'condition': 'checkout_mac',",
    '  },',
    '}',
    '',
    'recursedeps = [("src/third_party/parent", "DEPS")]',
    'hooks = [{',
    "  'name': 'hook',",
    "  'action': ['echo', 'hi'],",
    '}]',
    '# a comment of its own at the end',
    ''
  ].join('\n'),
  // A parent whose var a child repeats: the answer of gclient comes from
  // the parent, the root shadows the file it recursed into.
  PARENT_FIXTURE = [
    'vars = {',
    "  'shared': 'parent',",
    "  'child_rev': '" + REV_C + "',",
    '}',
    'deps = {',
    "  'src/third_party/parent': 'https://example.com/p.git@' + Var('child_rev'),",
    '}',
    'recursedeps = ["src/third_party/parent"]',
    ''
  ].join('\n'),
  CHILD_FIXTURE = [
    'use_relative_paths = True',
    'vars = {',
    "  'shared': 'child',",
    '}',
    'deps = {',
    "  'subdir': 'https://example.com/' + Var('shared') + '/d.git@' + Var('child_rev'),",
    '}',
    ''
  ].join('\n'),
  // An `engine/` directory in the shape of the repository, outside of it.
  setup = async () => {
    const base = await tmpMake()
    const engine_dir = join(base, 'engine')
    await Promise.all([mkdir(base + '/embed'), mkdir(engine_dir)])
    await write(join(engine_dir, 'chromium.ver'), TAG + '\n')
    return { base, engine_dir, src_dir: join(engine_dir, 'src') }
  }

test('target_os is the host plus the extra systems', () => {
  expect(targetOsLi('mac', 'android, iOS ,android,,')).toEqual([
    0,
    ['mac', 'android', 'ios']
  ])
  expect(targetOsLi('linux', '')).toEqual([0, ['linux']])
  expect(targetOsLi('mac', 'zos')).toEqual([ERR_OS, 'zos'])
})

test('.gclient is unmanaged and takes the slimming switch upstream offers', () => {
  expect(gclientText(CHROMIUM_GIT, ['mac', 'ios'])).toBe(
    [
      'solutions = [',
      '  {',
      '    "name": "src",',
      '    "url": "https://atomgit.com/net3/chromium.git",',
      '    "managed": False,',
      '    "custom_vars": {',
      '      "checkout_configuration": "small"',
      '    },',
      '  },',
      ']',
      '',
      'target_os = [ "mac", "ios" ]',
      ''
    ].join('\n')
  )
})

test('a DEPS file parses Var, the {var} templates, the gcs and cipd rows', () => {
  const [vars, deps, recurse_li] = depsParse(DEPS_FIXTURE, 'DEPS', {})
  expect(vars.chromium_git).toBe('https://chromium.googlesource.com')
  expect(vars.an_str).toBe('2@30.0.1')
  // The tuple names its DEPS file, DEPS or nothing.
  expect(recurse_li).toEqual(['src/third_party/parent'])
  const git = gitLi(deps, ''),
    gcs = gcsLi(deps, ''),
    cipd = cipdLi(deps, '')
  // Var() assembled the url of the first dep.
  expect(git[0]).toEqual([
    'third_party/a',
    'https://chromium.googlesource.com/a.git',
    REV_A,
    null
  ])
  // The `{var}` of the name and of the url expanded.
  expect(git[1]).toEqual([
    'third_party/example/b',
    'https://example.com/example/b.git',
    REV_B,
    null
  ])
  expect(git.map((row) => row[DEP_PATH])).toEqual([
    'third_party/a',
    'third_party/example/b',
    'third_party/cond_a'
  ])
  expect(git[0][DEP_URL]).toBe('https://chromium.googlesource.com/a.git')
  expect(git[0][DEP_REV]).toBe(REV_A)
  expect(git[1][DEP_COND]).toBe(null)
  expect(git[2][DEP_COND]).toBe('checkout_ios')
  // The condition of the gcs entry, literals concatenated behind
  // parentheses, merged with the one of the object; the sizes stay numbers.
  expect(gcs[0][GCS_PATH]).toBe('third_party/gcs')
  expect(gcs[0][GCS_OBJECT]).toBe('Mac/one.tar.xz')
  expect(gcs[0][GCS_SHA]).toBe('c0')
  expect(gcs[0][GCS_SIZE]).toBe(640)
  expect(gcs[0][GCS_COND]).toBe('host_os == "mac" and non_git_source')
  expect(gcs[1][GCS_COND]).toBe('host_os == "mac" and non_git_source')
  expect(gcs[1][GCS_FILE]).toBe('')
  // The cipd rows carry their condition, the `${{platform}}` of the
  // package name stays a literal `${platform}`, escaped the way
  // str.format escapes it.
  expect(cipd).toEqual([['third_party/cipd_tool', 'checkout_mac']])
  expect(deps['src/third_party/cipd_tool'].packages[0].package).toBe(
    'tool/${platform}'
  )
})

test('a revision that is not a full sha goes out with its own line', () => {
  const line_li = [],
    log = console.log
  console.log = (...arg_li) => line_li.push(arg_li.join(' '))
  try {
    const git = gitLi(
      {
        'src/third_party/tagged': 'https://example.com/t.git@some_tag',
        'src/third_party/full': 'https://example.com/f.git@' + REV_A
      },
      ''
    )
    expect(git).toEqual([
      ['third_party/full', 'https://example.com/f.git', REV_A, null]
    ])
  } finally {
    console.log = log
  }
  expect(line_li).toEqual([
    'third_party/tagged: pinned to some_tag, gclient brings it'
  ])
})

test('a recursedep answers the vars of its parents over its own', () => {
  const parent_vars = depsParse(PARENT_FIXTURE, 'DEPS', {})[0],
    parent_rec = depsParse(PARENT_FIXTURE, 'DEPS', {})[2]
  expect(parent_rec).toEqual(['src/third_party/parent'])
  expect(parent_vars.shared).toBe('parent')
  // The relative name of the child lands under the directory of the DEPS
  // file, and `shared` answers `parent` although the child says `child`.
  const [child_vars, child_deps] = depsParse(
      CHILD_FIXTURE,
      'parent/DEPS',
      parent_vars
    ),
    child_git = gitLi(child_deps, 'third_party/parent')
  expect(child_vars.shared).toBe('parent')
  expect(child_git).toEqual([
    [
      'third_party/parent/subdir',
      'https://example.com/parent/d.git',
      REV_C,
      null
    ]
  ])
  // A name of `src/...` stays from the source root whatever base it gets,
  // but under use_relative_paths every name joins the directory of the
  // DEPS file, `src/` in it included, like the _postprocess_deps of
  // gclient does.
  expect(depPath('src/x/y', 'third_party/parent')).toBe('x/y')
  expect(depPath('src/x/y', 'third_party/parent', true)).toBe(
    'third_party/parent/src/x/y'
  )
})

test('a construct a DEPS file may not use fails the parse loudly', () => {
  expect(() => depsParse("x = foobar('a')\n", 'DEPS', {})).toThrow(
    /foobar is not a call/
  )
  // gclient knows Str and Var only.
  expect(() =>
    depsParse("deps = {\n  'd': Condition('c', 'u@1'),\n}\n", 'DEPS', {})
  ).toThrow(/Condition is not a call/)
  expect(() =>
    depsParse(
      "vars = {\n  'a': '1',\n}\ndeps = {\n  'd': Var('b') + 'x',\n}\n",
      'DEPS',
      {}
    )
  ).toThrow(/Var\(b\) is defined nowhere/)
  // A `{var}` of a name that answers nowhere.
  expect(() =>
    depsParse("deps = {\n  'src/{nope}/d': 'u@1',\n}\n", 'DEPS', {})
  ).toThrow(/\{nope\} is defined nowhere/)
  expect(() => depsParse("x = Str('a', 'b')\n", 'DEPS', {})).toThrow(
    /Str takes one string/
  )
  expect(() =>
    depsParse("deps = {\n  'd': 'u@1',\n  'd': 'v@2',\n}\n", 'DEPS', {})
  ).toThrow(/the key "d" of the dict is given twice/)
  expect(() => depsParse('x = 1\nx = 2\n', 'DEPS', {})).toThrow(
    /x is assigned twice/
  )
  // A recursedep whose DEPS file has another name.
  expect(() =>
    depsParse('recursedeps = [("src/t", "DEPS.of.dawn")]\n', 'DEPS', {})
  ).toThrow(/only DEPS is supported/)
  // A name out of src/ without use_relative_paths would resolve to the
  // wrong directory.
  expect(() =>
    depsParse("deps = {\n  'third_party/d': 'u@1',\n}\n", 'DEPS', {})
  ).toThrow(/not under src\/ and use_relative_paths is not set/)
  // With the flag the relative name goes through.
  const [, rel_deps] = depsParse(
    'use_relative_paths = True\ndeps = {\n  "sub/d": "u@1",\n}\n',
    'DEPS',
    {}
  )
  expect(Object.keys(rel_deps)).toEqual(['sub/d'])
})

test('the fetch commands of the prefetch are pure and exact', () => {
  const url = 'https://chromium.googlesource.com/v8/v8.git',
    rev = '1234567890abcdef1234567890abcdef12345678',
    opt = [
      '-c',
      'http.lowSpeedLimit=2000',
      '-c',
      'http.lowSpeedTime=45',
      '-c',
      'http.version=HTTP/1.1'
    ]
  // HEAD goes in as a have: the shallow clones of gclient carry no ref.
  expect(plainFetchCmd(url, rev)).toEqual([
    'git',
    ...opt,
    'fetch',
    '--no-tags',
    '--depth=1',
    '--negotiation-include=HEAD',
    url,
    rev
  ])
  // The promisor remote of a batched fetch lives for the fetch only.
  expect(promisorSetLi(url)).toEqual([
    ['git', 'config', 'remote.pcbatch.url', url],
    ['git', 'config', 'remote.pcbatch.promisor', 'true'],
    ['git', 'config', 'remote.pcbatch.partialclonefilter', 'blob:none'],
    ['git', 'config', 'extensions.partialClone', 'pcbatch']
  ])
  expect(promisorRmLi()).toEqual([
    ['git', 'config', '--unset-all', 'remote.pcbatch.url'],
    ['git', 'config', '--unset-all', 'remote.pcbatch.promisor'],
    ['git', 'config', '--unset-all', 'remote.pcbatch.partialclonefilter'],
    ['git', 'config', '--unset-all', 'extensions.partialClone']
  ])
  expect(treesFetchCmd(rev)).toEqual([
    'git',
    ...opt,
    'fetch',
    '--no-tags',
    '--depth=1',
    '--filter=blob:none',
    '--negotiation-include=HEAD',
    'pcbatch',
    rev
  ])
  expect(missingBlobCmd(rev)).toEqual([
    'git',
    'rev-list',
    '--objects',
    '--missing=print',
    '--no-object-names',
    rev,
    '--not',
    'HEAD'
  ])
  // Noop negotiation sends no have, so the batch asks exactly its oids.
  expect(blobsFetchCmd()).toEqual([
    'git',
    '-c',
    'fetch.negotiationAlgorithm=noop',
    ...opt,
    'fetch',
    'pcbatch',
    '--no-tags',
    '--no-write-fetch-head',
    '--recurse-submodules=no',
    '--filter=blob:none',
    '--stdin'
  ])
  expect(gcsUrl('chromium-browser-clang', 'Mac_arm64/x.tar.xz')).toBe(
    'https://storage.googleapis.com/chromium-browser-clang/Mac_arm64/x.tar.xz'
  )
  expect(curlCmd(url, '/tmp/x.tar.xz')).toEqual([
    'curl',
    '-sS',
    '-L',
    '-C',
    '-',
    '--speed-limit',
    '2000',
    '--speed-time',
    '45',
    '-m',
    '1800',
    '-o',
    '/tmp/x.tar.xz',
    url
  ])
})

test('a batch asks bare oids one a line and halves when it fails', async () => {
  const batch = blobBatchLi(
    ['a1', 'b2', 'c3', 'd4', 'e5'].concat(Array(61).fill('x'))
  )
  // 64 blobs a batch, the last one takes the rest.
  expect(batch.map((group) => group.length)).toEqual([64, 2])
  expect(batch[0][0]).toBe('a1')
  expect(batch[0][BLOB_BATCH - 1]).toBe('x')

  const call_li = [],
    // More than two oids never cross, two do: the halves have to split.
    run = async (cmd_li, cwd, stdin) => {
      call_li.push([cmd_li, stdin])
      return stdin.trim().split('\n').length > 2 ? 'too much' : ''
    }
  expect(await pull('repo', ['a1', 'b2', 'c3', 'd4'], run)).toBe(true)
  expect(call_li).toEqual([
    [blobsFetchCmd(), 'a1\nb2\nc3\nd4\n'],
    [blobsFetchCmd(), 'a1\nb2\n'],
    [blobsFetchCmd(), 'c3\nd4\n']
  ])
  // A single blob that never arrives fails the pull, without a split.
  let lone = 0
  expect(
    await pull('repo', ['x9'], async () => {
      ++lone
      return 'nope'
    })
  ).toBe(false)
  expect(lone).toBe(1)
})

test('the net attempts alternate the proxy of the environment with direct', () => {
  process.env.HTTPS_PROXY = 'http://127.0.0.1:9'
  const first = netEnv(),
    second = netEnv(),
    third = netEnv()
  // The attempts alternate, whatever the parity the run started with.
  expect(second[1]).toBe(!first[1])
  expect(third[1]).toBe(first[1])
  for (const [env, with_proxy] of [first, second, third]) {
    expect(env.GIT_NO_LAZY_FETCH).toBe('1')
    expect(env.NO_PROXY).toBe('localhost,127.0.0.1')
    // A proxy attempt takes the proxy of the environment, a direct one
    // drops every proxy key; none is ever added or written to a config.
    if (with_proxy) expect(env.HTTPS_PROXY).toBe('http://127.0.0.1:9')
    else PROXY_KEY_LI.forEach((key) => expect(key in env).toBe(false))
  }
  delete process.env.HTTPS_PROXY
  // Without a proxy in the environment every attempt goes direct.
  expect(netEnv()[1]).toBe(false)
  expect(netEnv()[1]).toBe(false)
})

test('--skip-cipd adds --ignore-dep-type cipd to the sync step alone', () => {
  expect(stepLi(TAG, true, 'origin', true)[1]).toEqual([
    'gclient sync',
    '.',
    [
      [
        'gclient',
        'sync',
        '--no-history',
        '--force',
        '--reset',
        '--nohooks',
        '--delete_unversioned_trees',
        '--ignore-dep-type',
        'cipd'
      ]
    ]
  ])
  // The five steps keep their order, the rest of the commands stay.
  expect(stepLi(TAG, true, 'origin', true).map(([title]) => title)).toEqual(
    stepLi(TAG, true).map(([title]) => title)
  )
  expect(stepLi(TAG, true, 'origin', false)[1][2]).toEqual(
    stepLi(TAG, true)[1][2]
  )
})

test('the plan, the cond and the install take the python of -BsE', () => {
  const plan = gcsPlanCmd('py', '/engine')
  expect(plan[0]).toBe('py')
  expect(plan[1]).toBe('-BsE')
  expect(plan[2].endsWith('syncGcs.py')).toBe(true)
  expect(plan[3]).toBe('plan')
  expect(plan.slice(4)).toEqual(['/engine'])
  const cond = gcsCondCmd('py', '/engine')
  expect(cond[3]).toBe('cond')
  expect(cond.slice(4)).toEqual(['/engine'])
  const install = gcsInstallCmd('py', '/engine', '/dl')
  expect(install[3]).toBe('install')
  expect(install.slice(4)).toEqual(['/engine', '/dl'])
})

test('a sync is the four steps thorium validated and a bootstrap', () => {
  const ref = '+refs/tags/' + TAG + ':refs/tags/' + TAG,
    [fetch_li, sync_li, clean_li, hook_li, boot_li] = stepLi(TAG, true)
  expect(fetch_li).toEqual([
    'fetch the tag',
    'src',
    [
      ['git', 'fetch', '--depth=1', '--force', 'origin', ref],
      ['git', 'checkout', '--detach', '--force', 'refs/tags/' + TAG]
    ]
  ])
  expect(sync_li).toEqual([
    'gclient sync',
    '.',
    [
      [
        'gclient',
        'sync',
        '--no-history',
        '--force',
        '--reset',
        '--nohooks',
        '--delete_unversioned_trees'
      ]
    ]
  ])
  expect(clean_li).toEqual(['git clean', 'src', [['git', 'clean', '-ffd']]])
  expect(hook_li).toEqual(['gclient runhooks', '.', [['gclient', 'runhooks']]])
  // The tree's own gn, gclient and ninja work only after this one.
  expect(boot_li).toEqual([
    'bootstrap depot_tools',
    'src/third_party/depot_tools',
    [['./ensure_bootstrap']]
  ])
  // The hooks are the one step a flag can leave out.
  expect(stepLi(TAG, false)[3]).toEqual(['gclient runhooks', '.', []])
  // The fetch takes the remote of the plan, origin stays the default.
  expect(stepLi(TAG, true, GITHUB)[0][2][0]).toEqual([
    'git',
    'fetch',
    '--depth=1',
    '--force',
    GITHUB,
    '+refs/tags/' + TAG + ':refs/tags/' + TAG
  ])
})

test('the tree must sit on the pinned tag', async () => {
  const { src_dir } = await setup()
  await mkdir(src_dir)
  const git = gitOf(src_dir)
  await git('init', '-q')
  await write(join(src_dir, 'VERSION'), '1\n')
  await git('add', '-A')
  await git('commit', '-q', '-m', 'tag')
  await git('tag', TAG)
  const [, tagged] = await git('rev-parse', 'HEAD')
  await write(join(src_dir, 'VERSION'), '2\n')
  await git('commit', '-qam', 'after')
  const [, after] = await git('rev-parse', 'HEAD')
  expect(await tagCheck(src_dir, TAG)).toEqual([ERR_TAG, after, tagged])
  await git('checkout', '-q', '--detach', TAG)
  expect(await tagCheck(src_dir, TAG)).toEqual([0, tagged, tagged])
  expect(await tagCheck(src_dir, '170.0.0.0')).toEqual([
    ERR_TAG,
    tagged,
    '(no tag)'
  ])
})

test('--init creates the source tree, the link and .gclient without a network', async () => {
  const { engine_dir, src_dir } = await setup(),
    fork = 'https://atomgit.com/net3/chromium.git'
  expect(
    await syncRun(engine_dir, [
      [OPT_INIT, true],
      [OPT_OS, 'android,ios']
    ])
  ).toEqual([0, ''])
  expect([
    existsSync(join(src_dir, '.git')),
    await gitOf(src_dir)('remote', 'get-url', 'origin')
  ]).toEqual([true, [0, CHROMIUM_GIT]])
  // The link sits in the source root: GN resolves // from there.
  expect(await readlink(join(src_dir, 'web0'))).toBe('../../embed')
  expect(await read(join(engine_dir, '.gclient'))).toBe(
    gclientText(CHROMIUM_GIT, [HOST_OS, 'android', 'ios'])
  )
  // A second run with the same remote leaves the tree alone.
  expect(await syncRun(engine_dir, [[OPT_INIT, true]])).toEqual([0, ''])
  // A second run keeps the tree and only follows a new remote.
  expect(
    await syncRun(engine_dir, [
      [OPT_INIT, true],
      [OPT_REMOTE, fork]
    ])
  ).toEqual([0, ''])
  expect(await gitOf(src_dir)('remote', 'get-url', 'origin')).toEqual([0, fork])
})

test('a sync brings the link of the source root back', async () => {
  const { base, engine_dir, src_dir } = await setup(),
    bin_dir = join(base, 'bin'),
    depot_dir = join(src_dir, 'third_party', 'depot_tools'),
    log_path = join(base, 'sync.log'),
    link_path = join(src_dir, 'web0'),
    // Stub git and gclient: every call is logged, `git clean` drops the link
    // like the real one does, `rev-parse` goes on to the real git.
    stub = async (path, body_li) => {
      await mkdir(dirname(path), { recursive: true })
      await write(path, ['#!/bin/sh', ...body_li, 'exit 0', ''].join('\n'))
      await chmod(path, 0o755)
    },
    git = gitOf(src_dir)
  await mkdir(bin_dir)
  await mkdir(src_dir)
  await git('init', '-q')
  await write(join(src_dir, 'VERSION'), '1\n')
  await git('add', '-A')
  await git('commit', '-q', '-m', 'tag')
  await git('tag', TAG)
  await stub(join(bin_dir, 'git'), [
    'echo "git $*" >> "$SYNC_LOG"',
    'case "$1" in',
    '  rev-parse) exec "' + Bun.which('git') + '" "$@" ;;',
    '  clean) [ -e web0 ] && echo "clean: link was there" >> "$SYNC_LOG"',
    '    /bin/rm -f web0 ;;',
    'esac'
  ])
  await stub(join(depot_dir, 'gclient'), ['echo "gclient $*" >> "$SYNC_LOG"'])
  await stub(join(depot_dir, 'ensure_bootstrap'), [
    'echo "ensure_bootstrap $*" >> "$SYNC_LOG"'
  ])
  process.env.PATH = bin_dir
  process.env.SYNC_LOG = log_path
  expect(
    await syncRun(engine_dir, [
      [OPT_INIT, true],
      [OPT_SYNC, true]
    ])
  ).toEqual([0, ''])
  // The clean of the third step took the link, the end of the sync put it
  // back: the build graph needs it for //web0.
  const log = await read(log_path)
  expect(log).toContain('clean: link was there')
  expect(log.indexOf('git clean -ffd')).toBeLessThan(
    log.indexOf('gclient runhooks')
  )
  expect(log.trim().split('\n').at(-1)).toBe('ensure_bootstrap')
  expect(await readlink(link_path)).toBe('../../embed')
  // A sync fetches the tag from the remote of --remote, the default stays
  // origin of the tree.
  expect(log).toContain('git fetch --depth=1 --force origin +refs/tags/' + TAG)
  await syncRun(engine_dir, [
    [OPT_SYNC, true],
    [OPT_REMOTE, GITHUB]
  ])
  const more_log = (await read(log_path)).slice(log.length)
  expect(more_log).toContain(
    'git fetch --depth=1 --force ' + GITHUB + ' +refs/tags/' + TAG
  )
  expect(more_log).not.toContain('force origin')
  // A directory of that name is not ours to remove.
  await rm(link_path)
  await mkdir(link_path)
  expect(await syncRun(engine_dir, [[OPT_SYNC, true]])).toEqual([
    ERR_LINK,
    link_path
  ])
  expect(existsSync(join(link_path, '.'))).toBe(true)
})

test('--sync refuses to run without a gclient anywhere', async () => {
  const { base, engine_dir } = await setup()
  await mkdir(join(base, 'empty'))
  process.env.PATH = join(base, 'empty')
  expect(await syncRun(engine_dir, [[OPT_SYNC, true]])).toEqual([
    ERR_NO_GCLIENT,
    expect.stringContaining('depot_tools')
  ])
  expect(existsSync(join(engine_dir, 'src'))).toBe(false)
  // Even with --init nothing is written before the gclient check.
  expect(
    await syncRun(engine_dir, [
      [OPT_INIT, true],
      [OPT_SYNC, true]
    ])
  ).toEqual([ERR_NO_GCLIENT, expect.stringContaining('depot_tools')])
  expect(existsSync(join(engine_dir, 'src'))).toBe(false)
  expect(existsSync(join(engine_dir, '.gclient'))).toBe(false)
})

test('the tree carries its own gclient once DEPS brought it', async () => {
  const { base, engine_dir, src_dir } = await setup(),
    bin_dir = join(base, 'bin'),
    // Bun.which reads PATH at launch only: the lookup runs in a child.
    find = () =>
      cmdRun(
        [
          process.execPath,
          '-e',
          'const m = await import("./script/lib/syncRun.js"); console.log(m.gclientFind(process.argv[1]))',
          engine_dir
        ],
        ROOT
      )
  await mkdir(bin_dir)
  process.env.PATH = bin_dir
  expect(await find()).toEqual([0, '\n'])
  // PATH brings the tree up in the first place.
  const on_path = join(bin_dir, 'gclient')
  await write(on_path, '#!/bin/sh\nexit 0\n')
  await chmod(on_path, 0o755)
  expect(await find()).toEqual([0, on_path + '\n'])
  // The tree's own one is the revision the release pins, it goes first.
  const own = join(src_dir, 'third_party', 'depot_tools', 'gclient')
  await mkdir(dirname(own), { recursive: true })
  await write(own, '#!/bin/sh\n')
  expect(await find()).toEqual([0, own + '\n'])
})

test('the tag is four numbers and --tag pins it', async () => {
  const { engine_dir } = await setup()
  expect(
    await syncRun(engine_dir, [
      [OPT_TAG, 'main'],
      [OPT_IS_DRY, true]
    ])
  ).toEqual([ERR_VER, 'main'])
  expect(
    await syncRun(engine_dir, [
      [OPT_OS, 'zos'],
      [OPT_IS_DRY, true]
    ])
  ).toEqual([ERR_OS, 'zos'])
  // A dry run leaves the pinned tag alone, a real run writes the new one.
  expect(
    await syncRun(engine_dir, [
      [OPT_TAG, '170.0.1000.1'],
      [OPT_IS_DRY, true]
    ])
  ).toEqual([0, ''])
  expect(await read(join(engine_dir, 'chromium.ver'))).toBe(TAG + '\n')
  expect(
    await syncRun(engine_dir, [
      [OPT_TAG, '170.0.1000.1'],
      [OPT_INIT, true]
    ])
  ).toEqual([0, ''])
  expect(await read(join(engine_dir, 'chromium.ver'))).toBe('170.0.1000.1\n')
})

test('a failed sync leaves the pinned tag in place', async () => {
  const { base, engine_dir, src_dir } = await setup(),
    bin_dir = join(base, 'bin'),
    depot_dir = join(src_dir, 'third_party', 'depot_tools')
  await mkdir(bin_dir)
  await mkdir(depot_dir, { recursive: true })
  // A git that fails on the first step, a gclient the run finds in the tree.
  await write(join(bin_dir, 'git'), '#!/bin/sh\nexit 128\n')
  await chmod(join(bin_dir, 'git'), 0o755)
  await write(join(depot_dir, 'gclient'), '#!/bin/sh\nexit 0\n')
  await chmod(join(depot_dir, 'gclient'), 0o755)
  process.env.PATH = bin_dir
  expect(
    await syncRun(engine_dir, [
      [OPT_TAG, '170.0.1000.1'],
      [OPT_SYNC, true]
    ])
  ).toEqual([
    ERR_CMD,
    'git fetch --depth=1 --force origin +refs/tags/170.0.1000.1:refs/tags/170.0.1000.1',
    expect.any(Number)
  ])
  // The tree never reached the tag, so the version file keeps the old one.
  expect(await read(join(engine_dir, 'chromium.ver'))).toBe(TAG + '\n')
})

test('the command line prints the plan and touches nothing', async () => {
  const run = (...arg_li) => scriptRun('script/chromiumSync.js', ...arg_li),
    engine_dir = join(ROOT, 'engine'),
    // The plan of the real tree names the version the tree pins.
    pinned = (await read(join(engine_dir, 'chromium.ver'))).trim(),
    before_li = (await readdir(engine_dir)).sort(),
    [code, out] = await run('--dry-run')
  expect(code).toBe(0)
  expect(out).toContain(gclientText(CHROMIUM_GIT, [HOST_OS]) + '\n')
  // The env of every step and the prefetch are part of the plan.
  expect(out).toContain(
    '# every step runs with UV_CONCURRENT_DOWNLOADS=2 UV_HTTP_TIMEOUT=300'
  )
  expect(out).toContain('== prefetch ==')
  TITLE_LI.forEach((title) => expect(out).toContain(title))
  expect(out).toContain(
    '(src) $ git fetch --depth=1 --force origin +refs/tags/' + pinned
  )
  // Both --init and --sync leave the link in the source root.
  expect(out).toContain('(src) link web0 -> ../../embed')
  expect(out.trim().split('\n').at(-1)).toBe(
    'plan only: pass --init --sync to bring the tree to ' + pinned
  )
  // A bare run is the same plan.
  expect(await run()).toEqual([code, out])
  // --nohooks leaves the title of the hook step without a command.
  const [, hook_out] = await run('--sync', '--dry-run', '--nohooks')
  expect(hook_out).toContain(TITLE_LI[3] + '\n' + TITLE_LI[4])
  // --remote points the fetch of the tag at another mirror, the origin of
  // the tree stays where it is.
  const [, remote_out] = await run('--remote', GITHUB, '--dry-run')
  expect(remote_out).toContain(
    '(src) $ git fetch --depth=1 --force ' + GITHUB + ' +refs/tags/' + pinned
  )
  expect(remote_out).toContain(gclientText(GITHUB, [HOST_OS]) + '\n')
  expect(out).toContain(
    'git fetch --depth=1 --force origin +refs/tags/' + pinned
  )
  // Given twice, the last value of an option wins.
  const [, twice] = await run(
    '--tag',
    '170.0.0.0',
    '--tag',
    '171.0.0.0',
    '--dry-run'
  )
  expect(twice).toContain('+refs/tags/171.0.0.0:refs/tags/171.0.0.0')
  expect(twice).not.toContain('170.0.0.0')
  expect([
    (await readdir(engine_dir)).sort(),
    await read(join(engine_dir, 'chromium.ver')),
    await run('--bogus')
  ]).toEqual([
    before_li,
    pinned + '\n',
    [1, expect.stringContaining('unknown option: --bogus')]
  ])
}, 120000)

test('the install of a single-file object lands it executable', async () => {
  const py = Bun.which('python3'),
    depot = join(ROOT, 'engine/src/third_party/depot_tools'),
    src_bin = join(
      ROOT,
      'engine/src/third_party/clang-format/script/clang-format-diff.py'
    )
  // The install speaks through the gclient of the tree; without it there is
  // nothing to prove here.
  if (!py || !existsSync(join(depot, 'gclient.py')) || !existsSync(src_bin))
    return
  const { base, engine_dir } = await setup(),
    dl_dir = join(base, 'dl'),
    object_name = 'mac-format/clang-format'
  await mkdir(join(dl_dir, 'mac-format'), { recursive: true })
  await copyFile(src_bin, join(dl_dir, object_name))
  await mkdir(join(engine_dir, 'src', 'third_party'), { recursive: true })
  await symlink(
    depot,
    join(engine_dir, 'src', 'third_party', 'depot_tools'),
    'dir'
  )
  const hasher = new Bun.CryptoHasher('sha256')
  hasher.update(
    new Uint8Array(await Bun.file(join(dl_dir, object_name)).arrayBuffer())
  )
  const sha = hasher.digest('hex'),
    size = statSync(join(dl_dir, object_name)).size,
    plan = [
      [
        'third_party/buildtools/mac-format',
        'chromium-clang-format',
        object_name,
        sha,
        size,
        join(engine_dir, 'src', 'third_party', 'buildtools', 'mac-format'),
        'clang-format'
      ]
    ],
    proc = Bun.spawn(
      [
        py,
        '-BsE',
        join(import.meta.dirname, 'lib', 'syncGcs.py'),
        'install',
        engine_dir,
        dl_dir
      ],
      { cwd: base, stdin: 'pipe', stdout: 'pipe', stderr: 'pipe' }
    )
  proc.stdin.write(JSON.stringify(plan))
  proc.stdin.end()
  const [out, err, code] = await Promise.all([
    new Response(proc.stdout).text(),
    new Response(proc.stderr).text(),
    proc.exited
  ])
  expect(code).toBe(0)
  expect(out + err).toContain('installed ' + object_name)
  // The gsutil stat of the stub answers executable for a file that does not
  // unpack, and the bit of the tool survives into the tree.
  const installed = join(
      engine_dir,
      'src',
      'third_party',
      'buildtools',
      'mac-format',
      'clang-format'
    ),
    after = new Bun.CryptoHasher('sha256')
  after.update(new Uint8Array(await Bun.file(installed).arrayBuffer()))
  expect(statSync(installed).mode & 0o700).toBe(0o700)
  expect(after.digest('hex')).toBe(sha)
}, 60000)

test('a git dep out of its condition never reaches the prefetch', async () => {
  const { base, engine_dir, src_dir } = await setup()
  // The checkout of a holds its pinned revision already, so the unconditional
  // row goes through the prefetch without a fetch; b is not checked out at
  // all; the checkout of c exists, only its condition is false.
  await mkdir(join(src_dir, 'third_party', 'a'), { recursive: true })
  const git_a = gitOf(join(src_dir, 'third_party', 'a'))
  await git_a('init', '-q')
  await write(join(src_dir, 'third_party', 'a', 'VERSION'), '1\n')
  await git_a('add', '-A')
  await git_a('commit', '-q', '-m', 'a')
  const [, rev_a] = await git_a('rev-parse', 'HEAD')
  await mkdir(join(src_dir, 'third_party', 'c'), { recursive: true })
  await gitOf(join(src_dir, 'third_party', 'c'))('init', '-q')
  const rev_b = 'e'.repeat(40),
    rev_c = 'f'.repeat(40)
  await write(
    join(src_dir, 'DEPS'),
    [
      'vars = {',
      "  'a_rev': '" + rev_a + "',",
      "  'b_rev': '" + rev_b + "',",
      "  'c_rev': '" + rev_c + "',",
      '}',
      'deps = {',
      // One row without a condition ahead of two conditional ones, one true
      // and one false: the answers have to stay with their own rows.
      "  'src/third_party/a': 'https://example.com/a.git@' + Var('a_rev'),",
      "  'src/third_party/b': {",
      "    'url': 'https://example.com/b.git@' + Var('b_rev'),",
      "    'condition': 'checkout_mac',",
      '  },',
      "  'src/third_party/c': {",
      "    'url': 'https://example.com/c.git@' + Var('c_rev'),",
      "    'condition': 'checkout_android',",
      '  },',
      '}',
      ''
    ].join('\n')
  )
  // The conditions answer from the depot_tools of the real tree.
  await symlink(
    join(ROOT, 'engine/src/third_party/depot_tools'),
    join(src_dir, 'third_party', 'depot_tools'),
    'dir'
  )
  const called = [],
    line_li = [],
    log = console.log
  console.log = (...arg_li) => line_li.push(arg_li.join(' '))
  let state,
    // A pack that never crosses: the fixture gives the prefetch nothing to
    // ask for, so every call here would be one too many.
    run = async (cmd_li) => {
      called.push(cmd_li)
      return 'stub never crosses'
    }
  try {
    ;[state] = await prefetchRun(src_dir, engine_dir, false, false, run)
  } finally {
    console.log = log
  }
  expect(state).toBe(PF_OK)
  const text = line_li.join('\n')
  // The unconditional row and the true condition walk into the prefetch.
  expect(text).toContain('third_party/a: ' + rev_a.slice(0, 10) + ' is here')
  expect(text).toContain('third_party/b: not checked out, gclient brings it')
  // The false condition stops its row, and only its row, although the
  // checkout of c sits right there.
  expect(text).toContain(
    'third_party/c: out of its condition, gclient leaves it'
  )
  expect(text).not.toContain('third_party/c: not checked out')
  expect(text).not.toContain('third_party/b: out of its condition')
  expect(called).toEqual([])
}, 60000)

test('the conditions of the six real DEPS answer the way gclient does', async () => {
  const engine_dir = join(ROOT, 'engine'),
    src_dir = join(engine_dir, 'src'),
    depot = join(src_dir, 'third_party', 'depot_tools')
  // The walk of the tree as the sync would take it, one level of it at a
  // time, answers against the evaluator of gclient itself.
  if (
    !existsSync(join(depot, 'gclient_eval.py')) ||
    !existsSync(join(src_dir, 'DEPS'))
  )
    return
  const [root_eff, root_deps, , root_rel] = depsParse(
      await read(join(src_dir, 'DEPS')),
      'DEPS',
      {}
    ),
    level_li = [
      {
        name: 'DEPS',
        base_rel: '',
        content_path: join(src_dir, 'DEPS'),
        parent_eff: {},
        vars_eff: root_eff,
        deps: root_deps,
        use_rel: root_rel
      }
    ]
  for (const child of [
    'third_party/angle',
    'third_party/dawn',
    'third_party/openscreen/src',
    'third_party/devtools-frontend/src',
    'third_party/webpagereplay'
  ]) {
    const path = join(src_dir, child, 'DEPS')
    if (!existsSync(path)) continue
    const [vars_eff, deps, , use_rel] = depsParse(
      await read(path),
      child + '/DEPS',
      root_eff
    )
    level_li.push({
      name: child,
      base_rel: child,
      content_path: path,
      parent_eff: root_eff,
      vars_eff,
      deps,
      use_rel
    })
  }
  const script = [
      'import sys, json, os, argparse',
      'engine = sys.argv[1]',
      "sys.path.insert(0, os.path.join(engine, 'src', 'third_party', 'depot_tools'))",
      'import gclient, gclient_eval',
      "options = argparse.Namespace(deps_os=None, spec=None, verbose=False, config_filename='.gclient', revisions=None)",
      'os.chdir(engine)',
      'root = gclient.GClient.LoadCurrentConfig(options)',
      'if root is None:',
      '    root = gclient.GClient(engine, options)',
      'builtin = root.get_builtin_vars()',
      'custom = {}',
      'for s in root.dependencies:',
      '    custom.update(s.custom_vars)',
      'doc = json.load(sys.stdin)',
      'out = []',
      'for level in doc["levels"]:',
      '    content = open(level["content_path"]).read()',
      '    scope = gclient_eval.Exec(content, level["name"], vars_override=level["parent_eff"], builtin_vars=builtin)',
      '    variables = dict(scope.get("vars", {}))',
      '    variables.update(level["parent_eff"])',
      '    variables.update(builtin)',
      '    variables.update(custom)',
      '    out.append([bool(gclient_eval.EvaluateCondition(c, variables)) if c else True for c in level["cond_li"]])',
      'print(json.dumps(out))'
    ].join('\n'),
    proc = Bun.spawn([Bun.which('python3'), '-B', '-c', script, engine_dir], {
      cwd: ROOT,
      stdin: 'pipe',
      stdout: 'pipe',
      stderr: 'pipe'
    })
  proc.stdin.write(
    JSON.stringify({
      levels: level_li.map((level) => ({
        name: level.name,
        content_path: level.content_path,
        parent_eff: level.parent_eff,
        cond_li: gitLi(level.deps, level.base_rel, level.use_rel).map(
          (row) => row[3] ?? ''
        )
      }))
    })
  )
  proc.stdin.end()
  const [out, err, code] = await Promise.all([
    new Response(proc.stdout).text(),
    new Response(proc.stderr).text(),
    proc.exited
  ])
  expect(code).toBe(0)
  const answer_li = JSON.parse(out.split('\n')[0])
  // The rows of the dawn DEPS: three gclient answers to keep an eye on.
  const dawn = level_li.find((level) => level.name === 'third_party/dawn'),
    dawn_rows = gitLi(dawn.deps, dawn.base_rel, dawn.use_rel),
    dawn_idx = level_li.indexOf(dawn)
  expect(dawn_rows.find((row) => row[0].includes('directx-headers'))[0]).toBe(
    'third_party/dawn/third_party/directx-headers/src'
  )
  for (const [idx, level] of level_li.entries()) {
    const row_li = gitLi(level.deps, level.base_rel, level.use_rel),
      [kept_li, dropped_li] = await rowsInCondition(
        engine_dir,
        row_li,
        level.vars_eff
      ),
      kept_path_li = kept_li.map((row) => row[0]),
      dropped_path_li = dropped_li.map((row) => row[0])
    // Every row goes the way the evaluator of gclient answers, aligned with
    // its own condition.
    row_li.forEach((row, row_idx) => {
      const want = answer_li[idx][row_idx]
      expect(
        kept_path_li.includes(row[0])
          ? true
          : dropped_path_li.includes(row[0])
            ? false
            : null
      ).toBe(want)
    })
    if (level === dawn) {
      expect(kept_path_li).toContain(
        'third_party/dawn/third_party/directx-headers/src'
      )
      expect(kept_path_li.some((path) => path.includes('webgpu-cts'))).toBe(
        true
      )
      expect(dropped_path_li.some((path) => path.includes('abseil-cpp'))).toBe(
        true
      )
    }
  }
}, 60000)

test('a dry run leaves the temp dir of its run empty', async () => {
  const base = await tmpMake(),
    tmp_backup = process.env.TMPDIR
  process.env.TMPDIR = base
  try {
    const [code] = await scriptRun('script/chromiumSync.js', '--dry-run')
    expect(code).toBe(0)
  } finally {
    process.env.TMPDIR = tmp_backup
  }
  // The plan lives in memory: no download directory, no rows, no plan file.
  expect(existsSync(join(base, 'web0-gcs'))).toBe(false)
  expect(await readdir(base)).toEqual([])
}, 60000)

test('syncGcs.py compiles', async () => {
  const py = Bun.which('python3')
  expect(py, 'syncGcs.py needs a python3 on PATH to compile-check').toBeTruthy()
  const path = join(import.meta.dirname, 'lib', 'syncGcs.py'),
    // compile alone: no pyc, no __pycache__.
    [code, out] = await cmdRun(
      [
        py,
        '-c',
        'import sys; compile(open(sys.argv[1]).read(), sys.argv[1], "exec")',
        path
      ],
      ROOT
    )
  expect(code).toBe(0)
  expect(out).toBe('')
})
