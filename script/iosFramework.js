#!/usr/bin/env -S bun
// Packages a plugin cdylib as the framework an iOS app bundle signs (1103).
// The plugin host loads `plugin/<module>/<module>.framework/<module>` on iOS,
// the module name without the `web0_` prefix of the library.

import { chmod, copyFile, mkdir } from 'node:fs/promises'
import { basename, extname, join, resolve } from 'node:path'
import write from '@3-/write'
import { ERR_ARGS, argTake, errExit, optOf } from '../lib/arg.js'

const USAGE =
    'usage: ./script/iosFramework.js <dylib> [--out <dir>]\n' +
    'Writes <module>.framework: Info.plist, Modules/module.modulemap and the\n' +
    'binary, named as the iOS plugin host looks for them.',
  // The deployment target of the client, the upstream 26.0 of 1101.
  MIN_OS = '26.0',
  // The identifier of the app is org.web0.client; a plugin of it sits below.
  ID_HEAD = 'org.web0.plugin.',
  // The one option of the line: the directory of the framework.
  OPT_OUT = 1,
  SPEC = { '--out': [OPT_OUT] },
  ERR_IO = 2 // the dylib cannot be read or the framework cannot be written

export const // The module of a dylib: `libweb0_demo.dylib` is `demo`, the name
  // the host looks for. A dylib of no `web0_` prefix keeps its stem.
  moduleOf = (dylib_path) =>
    basename(dylib_path, extname(dylib_path))
      .replace(/^lib/, '')
      .replace(/^web0_/, ''),
  plistText = (module) =>
    [
      '<?xml version="1.0" encoding="UTF-8"?>',
      '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">',
      '<plist version="1.0">',
      '<dict>',
      '\t<key>CFBundleIdentifier</key>',
      '\t<string>' + ID_HEAD + module + '</string>',
      '\t<key>CFBundleExecutable</key>',
      '\t<string>' + module + '</string>',
      '\t<key>CFBundlePackageType</key>',
      '\t<string>FMWK</string>',
      '\t<key>MinimumOSVersion</key>',
      '\t<string>' + MIN_OS + '</string>',
      '</dict>',
      '</plist>',
      ''
    ].join('\n'),
  moduleMapText = (module) =>
    'framework module ' + module + ' {\n  export *\n}\n',
  // Writes the framework at `out_dir` from `dylib_path`: the binary under the
  // module name the host loads. Returns the module.
  frameworkMake = async (dylib_path, out_dir) => {
    const module = moduleOf(dylib_path),
      bin_path = join(out_dir, module)
    await mkdir(join(out_dir, 'Modules'), { recursive: true })
    await write(join(out_dir, 'Info.plist'), plistText(module))
    await write(
      join(out_dir, 'Modules', 'module.modulemap'),
      moduleMapText(module)
    )
    await copyFile(dylib_path, bin_path)
    await chmod(bin_path, 0o755)
    return module
  }

if (import.meta.main) {
  const [opt_li, positional_li] = argTake(SPEC, USAGE, 1),
    dylib_path = positional_li[0]
  if (dylib_path === undefined) errExit(ERR_ARGS, USAGE)
  const out_dir = resolve(
    optOf(opt_li, OPT_OUT) ?? moduleOf(dylib_path) + '.framework'
  )
  try {
    await frameworkMake(dylib_path, out_dir)
    console.log('framework: ' + out_dir)
  } catch (err) {
    errExit(ERR_IO, err.message)
  }
}
