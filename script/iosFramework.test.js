import { readFile, stat, writeFile } from 'node:fs/promises'
import { join } from 'node:path'
import { expect, test } from 'bun:test'
import { scriptRun, testOf } from '../lib/test.js'
import {
  frameworkMake,
  moduleMapText,
  moduleOf,
  plistText
} from './iosFramework.js'

const tmp = testOf('/tmp/web0-ios-framework-'),
  DY = 'fake dylib\n',
  // A dylib the script packages, its name carrying the module.
  dylibMake = async (name = 'libweb0_demo.dylib') => {
    const base = await tmp(),
      path = join(base, name)
    await writeFile(path, DY)
    return [base, path]
  },
  // The value of a string key of the plist text.
  plistOf = (text, key) =>
    new RegExp('<key>' + key + '</key>\\s*<string>([^<]*)</string>').exec(
      text
    )?.[1]

test('a dylib gives the module the host looks for', () => {
  expect(moduleOf('libweb0_demo.dylib')).toBe('demo')
  expect(moduleOf('/x/plugin/demo/libweb0_demo.dylib')).toBe('demo')
  // A dylib of no `web0_` prefix keeps its stem.
  expect(moduleOf('libcounter.dylib')).toBe('counter')
  expect(moduleOf('demo.dylib')).toBe('demo')
})

test('the plist declares a framework of the module', () => {
  const text = plistText('demo')
  expect(plistOf(text, 'CFBundleIdentifier')).toBe('org.web0.plugin.demo')
  expect(plistOf(text, 'CFBundleExecutable')).toBe('demo')
  expect(plistOf(text, 'CFBundlePackageType')).toBe('FMWK')
  expect(plistOf(text, 'MinimumOSVersion')).toBe('26.0')
})

test('the module map names the framework', () => {
  expect(moduleMapText('demo')).toBe('framework module demo {\n  export *\n}\n')
})

test('a framework holds the plist, the module map and the binary', async () => {
  const [base, dylib] = await dylibMake(),
    out_dir = join(base, 'demo.framework'),
    module = await frameworkMake(dylib, out_dir)
  expect(module).toBe('demo')
  expect(await readFile(join(out_dir, 'demo'), 'utf8')).toBe(DY)
  // The binary of a framework is executable, as the source was.
  expect((await stat(join(out_dir, 'demo'))).mode & 0o111).not.toBe(0)
  expect(await readFile(join(out_dir, 'Info.plist'), 'utf8')).toBe(
    plistText('demo')
  )
  expect(
    await readFile(join(out_dir, 'Modules', 'module.modulemap'), 'utf8')
  ).toBe(moduleMapText('demo'))
})

test('the command line packages the dylib into --out', async () => {
  const [base, dylib] = await dylibMake(),
    out_dir = join(base, 'demo.framework'),
    [code, out] = await scriptRun(
      'script/iosFramework.js',
      dylib,
      '--out',
      out_dir
    )
  expect([code, out]).toEqual([0, 'framework: ' + out_dir + '\n'])
  expect(await readFile(join(out_dir, 'demo'), 'utf8')).toBe(DY)
})

test('the command line needs a dylib and reports a missing one', async () => {
  expect((await scriptRun('script/iosFramework.js'))[0]).toBe(1)
  const [base] = await dylibMake(),
    [code, out] = await scriptRun(
      'script/iosFramework.js',
      join(base, 'gone.dylib'),
      '--out',
      join(base, 'gone.framework')
    )
  expect(code).toBe(2)
  expect(out).toContain('✗ [2]')
})
