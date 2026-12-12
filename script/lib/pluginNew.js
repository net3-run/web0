// Makes a plugin project from `template/plugin`: the crate, the entry script
// of the client and a page that imports the module of the plugin (0309).

import { statSync } from 'node:fs'
import { readdir } from 'node:fs/promises'
import { join, resolve } from 'node:path'
import read from '@1-/read'
import write from '@3-/write'
import { ROOT } from '../../lib/path.js'
import { NAME_RE, RESERVED_LI } from './pluginName.js'

export const USAGE = 'usage: bun script/pluginNew.js <name> [--force]',
  ERR_ARGS = 1,
  ERR_IO = 6,
  OPT_FORCE = 1,
  SPEC = { '--force': [OPT_FORCE, true] }

const TEMPLATE_DIR = resolve(import.meta.dirname, '../../template/plugin'),
  SDK_DIR = resolve(ROOT, 'crate/sdk/plugin'),
  // The version of the SDK: the one of the workspace.
  versionRead = async () => {
    const text = await read(resolve(ROOT, 'Cargo.toml')),
      at = text.indexOf('[workspace.package]')
    return /^version\s*=\s*"([^"]+)"/m.exec(text.slice(at))[1]
  },
  // The files below `dir`, as paths relative to it.
  fileLi = async (dir, prefix = '') => {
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
  if (!NAME_RE.test(name))
    return [
      ERR_ARGS,
      'not a plugin name: ' +
        name +
        ' (lower case, digits, _, opening on a letter or _)'
    ]
  if (RESERVED_LI.includes(name))
    return [ERR_ARGS, 'the name is a module of the client: ' + name]
  const info = statSync(dir, { throwIfNoEntry: false })
  if (info) {
    if (!info.isDirectory()) return [ERR_ARGS, 'not a directory: ' + dir]
    if (!force && (await readdir(dir)).length > 0)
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
