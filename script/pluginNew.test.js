import { existsSync } from 'node:fs'
import { readFile, readdir } from 'node:fs/promises'
import { join } from 'node:path'
import { expect, test } from 'bun:test'
import cmdRun from '../lib/cmd.js'
import { ROOT } from '../lib/path.js'
import { scriptRun, testOf } from '../lib/test.js'

const tmp = testOf('/tmp/web0-plugin-new-'),
  // `pluginNew` makes the directory of the name in the working directory:
  // the test runs it from a temporary one.
  run = (base, ...arg_li) =>
    cmdRun(
      [process.execPath, join(ROOT, 'script/pluginNew.js'), ...arg_li],
      base
    ),
  textOf = (path) => readFile(path, 'utf8')

test('a name makes the project of the template', async () => {
  const base = await tmp(),
    [code, out] = await run(base, 'demo')
  expect(code).toBe(0)
  expect(out).toContain('created demo')
  const file_li = await readdir(join(base, 'demo'))
  expect(file_li.sort()).toEqual(['Cargo.toml', 'main.js', 'src', 'ui'])
  const cargo = await textOf(join(base, 'demo', 'Cargo.toml'))
  // The project is one of its own and stays out of the workspace it is
  // copied into.
  expect(cargo).toContain('[workspace]')
  expect(cargo).toContain('crate-type = ["cdylib", "rlib"]')
  expect(cargo).toContain('name = "web0_plugin_demo"')
  expect(cargo).toContain('version = "0.1.0"')
  expect(cargo).toContain(
    'web0_plugin = { path = "' + join(ROOT, 'crate/sdk/plugin') + '" }'
  )
  expect(cargo).not.toContain('__NAME__')
  const main = await textOf(join(base, 'demo', 'main.js'))
  expect(main).toContain("import { loadPlugin } from 'web0:app'")
  expect(main).toContain("loadPlugin(['demo'])")
  // The page imports the module the library carries.
  const page = await textOf(join(base, 'demo', 'ui', 'main.js'))
  expect(page).toContain("from 'web0:demo'")
  const lib = await textOf(join(base, 'demo', 'src', 'lib.rs'))
  expect(lib).toContain('#[plugin(name = "demo")]')
})

test('a bad name and a name of the client fail without a file', async () => {
  const base = await tmp()
  expect((await run(base, 'Demo'))[0]).toBe(1)
  expect((await run(base, '9x'))[0]).toBe(1)
  expect((await run(base, 'window'))[0]).toBe(1)
  expect((await run(base, 'app'))[0]).toBe(1)
  expect(await readdir(base)).toEqual([])
})

test('a second run fails on the directory, --force overrides', async () => {
  const base = await tmp()
  expect((await run(base, 'demo'))[0]).toBe(0)
  const [code, out] = await run(base, 'demo')
  expect(code).toBe(1)
  expect(out).toContain('the directory is not empty')
  expect((await run(base, 'demo', '--force'))[0]).toBe(0)
  expect(await textOf(join(base, 'demo', 'Cargo.toml'))).toContain(
    'name = "web0_plugin_demo"'
  )
})

test('the dry run of the build prints the commands and writes nothing', async () => {
  const base = await tmp(),
    dir = join(base, 'demo')
  expect((await run(base, 'demo'))[0]).toBe(0)
  const [code, out] = await scriptRun(
    'script/pluginBuild.js',
    '--manifest-path',
    dir,
    '--target',
    'aarch64-apple-darwin',
    '--dry-run'
  )
  expect(code).toBe(0)
  // Without a run of cargo the module of the page is still unknown, so the
  // paths carry the placeholder of the name.
  expect(out.split('\n')).toEqual([
    'cargo: cargo build --manifest-path ' +
      join(dir, 'Cargo.toml') +
      ' --target aarch64-apple-darwin --message-format=json',
    'plugin: ' + join(dir, 'out', 'plugin', '<name>', 'libweb0_<name>.dylib'),
    'js-doc: ' + join(dir, 'out', 'plugin', '<name>', 'web0.<name>.js'),
    ''
  ])
  expect(existsSync(join(dir, 'out'))).toBe(false)
})
