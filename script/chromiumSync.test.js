import { existsSync } from 'node:fs'
import { chmod, mkdir, readdir, readlink, rm } from 'node:fs/promises'
import { dirname, join } from 'node:path'
import { expect, test } from 'bun:test'
import read from '@1-/read'
import write from '@3-/write'
import cmdRun from '../lib/cmd.js'
import { ROOT } from '../lib/path.js'
import { gitOf, scriptRun, testOf } from '../lib/test.js'
import { ERR_OS, gclientText, stepLi, targetOsLi } from './lib/syncPlan.js'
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
})
