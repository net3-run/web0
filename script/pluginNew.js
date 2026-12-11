#!/usr/bin/env -S bun
// Makes a plugin project from `template/plugin`: the crate, the entry script
// of the client and a page that imports the module of the plugin (0309).

import { existsSync } from 'node:fs'
import { readdir } from 'node:fs/promises'
import { join, resolve } from 'node:path'
import read from '@1-/read'
import write from '@3-/write'
import { argTake, errExit, optOf } from '../lib/arg.js'
import { ROOT } from '../lib/path.js'

const USAGE = 'usage: bun script/pluginNew.js <name> [--force]',
  // A name becomes a module of JS and a file name: the same rule as the macro
  // and the host.
  NAME_RE = /^[a-z_][a-z0-9_]*$/,
  // The modules of the client: a plugin of that name never loads.
  RESERVED_LI = ['window', 'app'],
  ERR_ARGS = 1,
  ERR_IO = 6,
  OPT_FORCE = 1,
  SPEC = { '--force': [OPT_FORCE, true] },
  TEMPLATE_DIR = resolve(import.meta.dirname, '../template/plugin'),
  SDK_DIR = resolve(ROOT, 'crate/sdk/plugin')

// The version of the SDK: the one of the workspace.
const versionRead = async () => {
  const text = await read(resolve(ROOT, 'Cargo.toml')),
    at = text.indexOf('[workspace.package]'),
    hit = at < 0 ? null : /^version\s*=\s*"([^"]+)"/m.exec(text.slice(at))
  return hit ? hit[1] : '0.1.0'
}

// The files below `dir`, as paths relative to it.
const fileLi = async (dir, prefix = '') => {
  const out = []
  for (const entry of await readdir(dir, { withFileTypes: true })) {
    const name = prefix ? join(prefix, entry.name) : entry.name
    if (entry.isDirectory())
      out.push(...(await fileLi(join(dir, entry.name), name)))
    else out.push(name)
  }
  return out
}

// Writes the template into `dir`, with the name, the SDK path and the version
// of the build.
export const pluginMake = async (name, dir, force) => {
  if (existsSync(dir)) {
    const entry_li = await readdir(dir)
    if (entry_li.length > 0 && !force)
      return [
        ERR_ARGS,
        'the directory is not empty: ' + dir + ' (--force overrides)'
      ]
  }
  const version = await versionRead(),
    sdk_path = SDK_DIR.replaceAll('\\', '/'),
    file_li = await fileLi(TEMPLATE_DIR)
  for (const file of file_li) {
    const text = await read(join(TEMPLATE_DIR, file))
    await write(
      join(dir, file),
      text
        .replaceAll('__NAME__', name)
        .replaceAll('__SDK_PATH__', sdk_path)
        .replaceAll('__VERSION__', version)
    )
  }
  return [0, file_li]
}

if (import.meta.main) {
  const [opt_li, positional_li] = argTake(SPEC, USAGE, 1),
    name = positional_li[0] ?? '',
    force = optOf(opt_li, OPT_FORCE, false) === true
  if (!NAME_RE.test(name))
    errExit(
      ERR_ARGS,
      'not a plugin name: ' +
        name +
        ' (lower case, digits, _, opening on a letter or _)'
    )
  if (RESERVED_LI.includes(name))
    errExit(ERR_ARGS, 'the name is a module of the client: ' + name)
  const dir = resolve(name)
  try {
    const [code, out] = await pluginMake(name, dir, force)
    if (code !== 0) errExit(code, out)
    console.log('created ' + name + ' in ' + dir)
    console.log(
      'build: bun ' +
        resolve(import.meta.dirname, 'pluginBuild.js') +
        ' --manifest-path ' +
        dir
    )
  } catch (err) {
    errExit(ERR_IO, err.message)
  }
}
