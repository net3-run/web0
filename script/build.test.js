import { existsSync } from 'node:fs'
import { chmod, mkdir, readFile, rm, writeFile } from 'node:fs/promises'
import { join, relative } from 'node:path'
import { afterEach, expect, test } from 'bun:test'
import reach from '../lib/graph.js'
import { ROOT } from '../lib/path.js'
import { scriptRun, testOf } from '../lib/test.js'
import { buildKey } from './lib/gnArg.js'
import { FEATURE_MAP } from './lib/featureTable.js'
import { buildEnv } from './lib/build.js'

const tmpMake = testOf('/tmp/web0-build-'),
  // What the shell of the host had for Go before a test put its own there.
  go_backup = [process.env.GOROOT, process.env.GOTOOLCHAIN],
  VER = '161.0.8207.0',
  MAC = 'aarch64-apple-darwin',
  KEY = buildKey(VER, MAC, reach(['preset-minimal'], FEATURE_MAP)),
  run = (...arg_li) => scriptRun('script/build.js', '--ver', VER, ...arg_li),
  // The command line of a build in the tree a test made.
  cli = (tree, ...arg_li) =>
    run(
      '--target',
      MAC,
      '--no-cc-wrapper',
      '--out',
      tree.out_dir,
      '--src',
      tree.src_dir,
      ...arg_li
    ),
  // A source tree with a stub of `gn` and one of `ninja`. The `gn` does
  // what a `gen` of valid arguments does, and notes that it ran: a build
  // runs `gn` once. The `ninja` writes down its arguments and whether the
  // Go of the host reached it, and stops on a `fail` file beside it. A
  // decoy of `ninja` on the PATH says so when it ever runs.
  treeMake = async () => {
    const base = await tmpMake(),
      src_dir = join(base, 'src'),
      out_dir = join(base, 'out'),
      depot = join(src_dir, 'third_party', 'depot_tools'),
      ninja_dir = join(src_dir, 'third_party', 'ninja'),
      ninja = join(ninja_dir, 'ninja'),
      stub = async (path, line_li) => {
        await writeFile(path, ['#!/bin/sh', ...line_li, ''].join('\n'))
        await chmod(path, 0o755)
      }
    await mkdir(join(base, 'bin'))
    await mkdir(depot, { recursive: true })
    await mkdir(ninja_dir, { recursive: true })
    // `$2` is the output directory of `gen`, the one `gn` a build runs.
    await stub(join(depot, 'gn'), [
      'echo "gen $2" >> "' + join(base, 'gn_call') + '"',
      'echo "Done. Made 1 target from 1 file in 0ms"'
    ])
    await stub(ninja, [
      '# $2 is the output directory, the rest the targets.',
      'echo "$*" > "' + join(base, 'ninja_arg') + '"',
      'env | grep -E "^(GOROOT|GOTOOLCHAIN)=" > "' +
        join(base, 'ninja_env') +
        '"',
      'if [ -f "' + join(base, 'fail') + '" ]; then',
      '  echo "ninja: build stopped"',
      '  exit 3',
      'fi'
    ])
    await stub(join(base, 'bin', 'ninja'), [
      'echo "the ninja of the host ran" >&2',
      'exit 9'
    ])
    // The tools of the stubs of the system stay, a compiler of the host
    // does not: the build takes its tools from the tree.
    process.env.PATH = join(base, 'bin') + ':/usr/bin:/bin'
    return { base, src_dir, out_dir, ninja }
  },
  textOf = (path) => readFile(path, 'utf8')

afterEach(() => {
  for (const [idx, key] of ['GOROOT', 'GOTOOLCHAIN'].entries())
    if (go_backup[idx] === undefined) delete process.env[key]
    else process.env[key] = go_backup[idx]
})

test('a build hands ninja the shell without the Go of the host', () => {
  const env = {
    PATH: '/bin',
    HOME: '/h',
    GOROOT: '/host/go',
    GOTOOLCHAIN: 'auto'
  }
  expect(buildEnv(env)).toEqual({ PATH: '/bin', HOME: '/h' })
  // The environment of the caller stays as it was.
  expect(env.GOROOT).toBe('/host/go')
})

test('ninja is the one of the tree, the client is its first target', async () => {
  const tree = await treeMake(),
    key_dir = join(tree.out_dir, KEY)
  // The shell carries a Go of its own, the build must not see it.
  process.env.GOROOT = '/host/go'
  process.env.GOTOOLCHAIN = 'auto'
  const [code, out] = await cli(
    tree,
    '--features',
    'preset-minimal',
    'web0:web0_core,web0:web0_buildflags'
  )
  expect(code).toBe(0)
  expect(out).toBe(
    [
      'build key: ' + KEY,
      'args: ' + key_dir + '/args.gn',
      'ninja: ' + tree.ninja
    ].join('\n') + '\n'
  )
  expect(await textOf(join(tree.base, 'ninja_arg'))).toBe(
    '-C ' + key_dir + ' web0:web0 web0:web0_core web0:web0_buildflags\n'
  )
  expect(await textOf(join(tree.base, 'ninja_env'))).toBe('')
  // The verification is one `gn gen`, the only `gn` of the run.
  expect(await textOf(join(tree.base, 'gn_call'))).toBe('gen ' + key_dir + '\n')
})

test('a dry run names the command line and needs no ninja', async () => {
  const tree = await treeMake()
  await rm(join(tree.src_dir, 'third_party', 'ninja'), { recursive: true })
  const [code, out] = await cli(
    tree,
    '--dry-run',
    '--features',
    'preset-minimal'
  )
  expect(code).toBe(0)
  const key_dir = join(tree.out_dir, KEY)
  expect(out.split('\n').slice(0, 3)).toEqual([
    'build key: ' + KEY,
    'args: ' + key_dir + '/args.gn',
    'ninja: ' + tree.ninja + ' -C ' + key_dir + ' web0:web0'
  ])
  // A dry run writes nothing and runs no `gn`.
  expect(existsSync(join(tree.base, 'gn_call'))).toBe(false)
})

test('a tree without ninja is refused before anything runs', async () => {
  const tree = await treeMake()
  await rm(join(tree.src_dir, 'third_party', 'ninja'), { recursive: true })
  expect(await cli(tree, '--features', 'preset-minimal')).toEqual([
    6,
    '✗ [6] ' +
      relative(ROOT, tree.ninja) +
      ': sync the source tree first, see bun script/chromiumSync.js\n'
  ])
})

test('a failing ninja reports its exit code', async () => {
  const tree = await treeMake(),
    key_dir = join(tree.out_dir, KEY)
  await writeFile(join(tree.base, 'fail'), '')
  expect(await cli(tree, '--features', 'preset-minimal')).toEqual([
    7,
    'build key: ' +
      KEY +
      '\nargs: ' +
      key_dir +
      '/args.gn\nninja: ' +
      tree.ninja +
      '\nninja: build stopped\n✗ [7] ninja exited with 3\n'
  ])
})

test('a failed gn gen removes the build directory it made', async () => {
  const tree = await treeMake(),
    key_dir = join(tree.out_dir, KEY),
    gn = join(tree.src_dir, 'third_party', 'depot_tools', 'gn')
  await writeFile(
    gn,
    [
      '#!/bin/sh',
      'echo "ERROR at build arg file:1:1: made up" >&2',
      'exit 1',
      ''
    ].join('\n')
  )
  await chmod(gn, 0o755)
  expect(await cli(tree, '--features', 'preset-minimal')).toEqual([
    5,
    '✗ [5] ERROR at build arg file:1:1: made up\n'
  ])
  // The directory of the failed run is gone: no shell for the next run.
  expect(existsSync(key_dir)).toBe(false)
  // A directory that was there before the run is not ours to remove.
  await mkdir(key_dir)
  await writeFile(join(key_dir, 'keep'), '')
  expect((await cli(tree, '--features', 'preset-minimal'))[0]).toBe(5)
  expect(existsSync(join(key_dir, 'keep'))).toBe(true)
})

test('no feature given is the default build', async () => {
  const tree = await treeMake(),
    key = buildKey(VER, MAC, reach(['preset-full', 'jit'], FEATURE_MAP))
  expect((await run('--bogus'))[0]).toBe(1)
  expect((await run('--features'))[0]).toBe(1)
  // A feature that is not in the table stops the build, as in gnGen.js.
  expect(await cli(tree, '--features', 'nope')).toEqual([3, '✗ [3] nope\n'])
  const [code, out] = await cli(tree, '--dry-run')
  expect(code).toBe(0)
  expect(out.split('\n')[0]).toBe('build key: ' + key)
})
