// Builds a plugin crate, places the dynamic library where the host looks for
// it, and writes the JSDoc stub of its page module (0309).

import { existsSync } from 'node:fs'
import { copyFile, mkdir, readdir, rm, stat } from 'node:fs/promises'
import { basename, dirname, join, resolve } from 'node:path'
import read from '@1-/read'
import write from '@3-/write'
import { optOf } from '../../lib/arg.js'
import cmdRun from '../../lib/cmd.js'
import { hostTriple, tripleLi } from '../../lib/host.js'
import { docText } from './pluginDoc.js'
import { metaMerge, metaParse, metaPlugin, metaPluginLi } from './pluginMeta.js'
import { NAME_RE } from './pluginName.js'

export const USAGE =
    'usage: bun script/pluginBuild.js [--target <triple>] [--release] [--watch]\n' +
    '       [--manifest-path <dir>] [--out <dir>] [--js-doc <path>]\n' +
    '       [--module <name>] [--no-copy] [--client <cmd>] [--dry-run]',
  // The exit codes of a build: the arguments, the target, cargo, the metadata,
  // the artifact and the file system.
  ERR_ARGS = 1,
  ERR_TARGET = 2,
  ERR_CARGO = 3,
  ERR_META = 4,
  ERR_ART = 5,
  ERR_IO = 6,
  // The options of the command line.
  OPT_TARGET = 1,
  OPT_RELEASE = 2,
  OPT_WATCH = 3,
  OPT_MANIFEST = 4,
  OPT_OUT = 5,
  OPT_JS_DOC = 6,
  OPT_MODULE = 7,
  OPT_NO_COPY = 8,
  OPT_CLIENT = 9,
  OPT_DRY = 10,
  SPEC = {
    '--target': [OPT_TARGET],
    '--release': [OPT_RELEASE, true],
    '--watch': [OPT_WATCH, true],
    '--manifest-path': [OPT_MANIFEST],
    '--out': [OPT_OUT],
    '--js-doc': [OPT_JS_DOC],
    '--module': [OPT_MODULE],
    '--no-copy': [OPT_NO_COPY, true],
    '--client': [OPT_CLIENT],
    '--dry-run': [OPT_DRY, true]
  },
  // The places of a build, as an array.
  PLAN_MANIFEST = 0,
  PLAN_MANIFEST_DIR = 1,
  PLAN_TARGET = 2,
  PLAN_RELEASE = 3,
  PLAN_OUT = 4,
  PLAN_DOC = 5,
  PLAN_MODULE = 6,
  PLAN_NO_COPY = 7,
  PLAN_CLIENT = 8,
  PLAN_DRY = 9,
  PLAN_META = 10,
  PLAN_SRC = 11,
  PLAN_OS = 12,
  PLAN_WATCH = 13,
  // The places of a build that worked.
  BUILD_NAME = 0,
  BUILD_MODULE = 1,
  BUILD_ART = 2,
  BUILD_DOC = 3,
  // A Rust target triple: the CPU, the vendor, the OS and the environment of a
  // cross build.
  TRIPLE_RE = /^[a-z0-9_]+(-[a-z0-9_.]+){1,3}$/,
  // The artifact format of the `target_os` of a triple: iOS builds the dylib
  // of macOS.
  ART_OS_MAP = {
    mac: 'mac',
    ios: 'mac',
    linux: 'linux',
    android: 'android',
    win: 'win'
  }

export const // The artifact format of a Rust target triple, '' where it names no target
  // of a build.
  artOs = (triple) => ART_OS_MAP[tripleLi(triple)?.[0]] ?? '',
  // The file of the library `stem` on the OS of a target.
  libFile = (stem, os) =>
    os === 'win'
      ? stem + '.dll'
      : 'lib' + stem + '.' + (os === 'mac' ? 'dylib' : 'so'),
  // The name of the library in the directory of the host.
  artName = (module, os) => libFile('web0_' + module, os),
  // The directory of one plugin under the output directory: an output that
  // already is the directory of the plugin stays it.
  pluginDirOf = (out, module) => {
    const base = resolve(out)
    return basename(dirname(base)) === 'plugin' && basename(base) === module
      ? base
      : join(base, 'plugin', module)
  },
  // The records the macros wrote, where a build that did not re-expand them
  // answers nothing.
  metaTextOf = async (path) => (existsSync(path) ? read(path) : ''),
  // The command line of cargo, before the build.
  cargoArgv = (plan) => [
    'cargo',
    'build',
    '--manifest-path',
    plan[PLAN_MANIFEST],
    ...(plan[PLAN_TARGET] ? ['--target', plan[PLAN_TARGET]] : []),
    ...(plan[PLAN_RELEASE] ? ['--release'] : []),
    '--message-format=json'
  ],
  // Cargo on a machine that has none: a build that failed, not a crash.
  cargoRun = async (cmd_li, cwd, env = process.env) => {
    try {
      return await cmdRun(cmd_li, cwd, false, env)
    } catch (err) {
      return [ERR_CARGO, err.message]
    }
  },
  // The plugin a metadata file names: the one plugin of the file.
  pluginNameOf = (record_li) => {
    const plugin_li = metaPluginLi(record_li)
    if (plugin_li.length === 1) return [0, plugin_li[0]]
    if (plugin_li.length === 0)
      return [ERR_META, 'the metadata names no plugin']
    return [
      ERR_META,
      'the metadata names ' +
        plugin_li.join(', ') +
        ': one crate holds one plugin'
    ]
  },
  // The cdylib of a compiler-artifact line of the crate built. The lines are
  // skimmed for the reason before they are parsed, the text of a
  // compiler-message can be long.
  artifactOf = (out, manifest) => {
    for (const line of out.split('\n')) {
      if (!line.includes('compiler-artifact')) continue
      let msg
      try {
        msg = JSON.parse(line)
      } catch {
        continue
      }
      if (msg.reason !== 'compiler-artifact') continue
      if (resolve(msg.manifest_path ?? '') !== manifest) continue
      if (!(msg.target?.kind ?? []).includes('cdylib')) continue
      const file = (msg.filenames ?? []).find((path) =>
        /\.(dylib|so|dll)$/.test(path)
      )
      if (file) return file
    }
    return ''
  },
  // The artifact of the target directory, where cargo printed no line of it.
  artifactFallback = async (plan) => {
    const manifest = plan[PLAN_MANIFEST],
      [code, out] = await cargoRun(
        [
          'cargo',
          'metadata',
          '--no-deps',
          '--format-version',
          '1',
          '--manifest-path',
          manifest
        ],
        plan[PLAN_MANIFEST_DIR]
      )
    if (code !== 0) return ''
    // The capture joins the errors of cargo to its output: a message that is
    // no metadata leaves the artifact to the candidates of the target
    // directory.
    let data
    try {
      data = JSON.parse(out)
    } catch {
      return ''
    }
    // The package of the manifest alone: `--manifest-path` still lists every
    // member of a workspace, and another crate builds no artifact of ours.
    const pkg = (data.packages ?? []).find(
        (pkg) => resolve(pkg.manifest_path) === manifest
      ),
      lib = (pkg?.targets ?? []).find((target) =>
        (target.kind ?? []).includes('cdylib')
      )?.name,
      target_dir = data.target_directory
    if (!lib || !target_dir) return ''
    // Cargo names the file of the library after the crate, whose `-` is a `_`.
    const file = libFile(lib.replaceAll('-', '_'), plan[PLAN_OS]),
      profile = plan[PLAN_RELEASE] ? 'release' : 'debug',
      // A cross build puts the artifact under `target/<triple>/<profile>`,
      // where a build of the host leaves it under `target/<profile>`.
      dir_li = plan[PLAN_TARGET]
        ? [
            join(target_dir, plan[PLAN_TARGET], profile),
            join(target_dir, profile)
          ]
        : [join(target_dir, profile)]
    return join(
      dir_li.find((dir) => existsSync(join(dir, file))) ?? dir_li[0],
      file
    )
  }

// The target directory of the crate: the one cargo was given, or the `target`
// beside the manifest.
const targetDirOf = (manifest_dir) =>
  process.env.CARGO_TARGET_DIR
    ? resolve(manifest_dir, process.env.CARGO_TARGET_DIR)
    : join(manifest_dir, 'target')

// The plan of a build from its options: the paths, the target and the module
// name. Returns [0, plan] or [code, message].
export const planOf = (opt_li) => {
  const manifest_arg = optOf(opt_li, OPT_MANIFEST) ?? '.',
    manifest_dir_arg = resolve(manifest_arg),
    manifest =
      basename(manifest_dir_arg) === 'Cargo.toml'
        ? manifest_dir_arg
        : join(manifest_dir_arg, 'Cargo.toml'),
    manifest_dir = dirname(manifest)
  if (!existsSync(manifest)) return [ERR_ARGS, 'no Cargo.toml at ' + manifest]
  const target = optOf(opt_li, OPT_TARGET) ?? hostTriple()
  if (!TRIPLE_RE.test(target))
    return [ERR_TARGET, 'not a target triple: ' + target]
  const os = artOs(target)
  if (!os)
    return [
      ERR_TARGET,
      'the target is not one of macOS, Linux, Windows, Android or iOS: ' +
        target
    ]
  const module = optOf(opt_li, OPT_MODULE) ?? '',
    client = optOf(opt_li, OPT_CLIENT) ?? '',
    watch = optOf(opt_li, OPT_WATCH, false) === true
  if (client && !watch) return [ERR_ARGS, '--client takes --watch']
  if (module && !NAME_RE.test(module))
    return [ERR_ARGS, 'not a module name: ' + module]
  const out = resolve(optOf(opt_li, OPT_OUT) ?? join(manifest_dir, 'out')),
    doc = optOf(opt_li, OPT_JS_DOC) ?? ''
  return [
    0,
    [
      manifest,
      manifest_dir,
      target,
      optOf(opt_li, OPT_RELEASE, false) === true,
      out,
      doc,
      module,
      optOf(opt_li, OPT_NO_COPY, false) === true,
      client,
      optOf(opt_li, OPT_DRY, false) === true,
      join(
        targetDirOf(manifest_dir),
        'web0-meta',
        basename(manifest_dir) + '.txt'
      ),
      join(manifest_dir, 'src'),
      os,
      watch
    ]
  ]
}

// The Rust files of the crate.
const rsLiOf = async (dir) => {
    const out = []
    for (const entry of await readdir(dir, { withFileTypes: true })) {
      const path = join(dir, entry.name)
      if (entry.isDirectory()) out.push(...(await rsLiOf(path)))
      else if (entry.name.endsWith('.rs')) out.push(path)
    }
    return out
  },
  // The fingerprint of what the macros expand: the manifest and every Rust
  // file of the crate, by path, modification time and size. Cargo re-expands
  // the macros of exactly these.
  sourceFp = async (manifest, src_dir) =>
    (
      await Promise.all(
        [manifest, ...(await rsLiOf(src_dir))].sort().map(async (path) => {
          const { mtimeMs, size } = await stat(path)
          return path + ':' + mtimeMs + ':' + size
        })
      )
    ).join('\n')

// Builds once, places the artifact and writes the JSDoc. The records of the
// macros stay in the target directory beside the fingerprint of the sources
// they came from: a build of unchanged sources runs cargo once and reuses
// them. Returns [0, what] or [code, message].
export const buildOnce = async (plan) => {
  const manifest = plan[PLAN_MANIFEST],
    manifest_dir = plan[PLAN_MANIFEST_DIR],
    meta_path = plan[PLAN_META],
    fp_path = meta_path + '.fp',
    env = { ...process.env, WEB0_META_OUT: meta_path },
    fp = await sourceFp(manifest, plan[PLAN_SRC]),
    // Cargo runs no macro of a crate whose sources did not change: the
    // records of the last build answer while the sources are the ones they
    // came from.
    cache =
      existsSync(meta_path) &&
      existsSync(fp_path) &&
      (await read(fp_path)) === fp
        ? await read(meta_path)
        : ''
  await mkdir(dirname(meta_path), { recursive: true })
  // The records of the last build are no part of this one.
  await rm(meta_path, { force: true })
  const [cargo_code, cargo_out] = await cargoRun(
    cargoArgv(plan),
    manifest_dir,
    env
  )
  if (cargo_code !== 0)
    return [
      ERR_CARGO,
      'cargo exited with ' + cargo_code + ': ' + cargo_out.trim()
    ]
  const fresh = await metaTextOf(meta_path),
    text = fresh || cache
  if (text.trim() === '')
    return [ERR_META, 'the macros wrote no record: check WEB0_META_OUT']
  // The records of the last build go back where they were, or the new ones
  // get the fingerprint of the sources they came from.
  if (fresh) await write(fp_path, fp)
  else await write(meta_path, cache)
  const record_li = metaMerge(metaParse(text)),
    [name_code, name] = pluginNameOf(record_li)
  if (name_code !== 0) return [name_code, name]
  // The module of the page is the name of the plugin, or the one given for a
  // name the client reserves.
  const module = plan[PLAN_MODULE] || name,
    dir = pluginDirOf(plan[PLAN_OUT], module),
    doc_path = plan[PLAN_DOC]
      ? resolve(plan[PLAN_DOC])
      : join(dir, 'web0.' + module + '.js'),
    art_path = join(dir, artName(module, plan[PLAN_OS]))
  try {
    if (!plan[PLAN_NO_COPY]) {
      const source =
        artifactOf(cargo_out, manifest) || (await artifactFallback(plan))
      if (source === '' || !existsSync(source))
        return [ERR_ART, 'the build has no cdylib: ' + source]
      await mkdir(dir, { recursive: true })
      await copyFile(source, art_path)
    }
    await write(doc_path, docText(metaPlugin(record_li, name), name, module))
  } catch (err) {
    return [ERR_IO, err.message]
  }
  return [0, [name, module, plan[PLAN_NO_COPY] ? '' : art_path, doc_path]]
}

// The command line a dry run prints.
export const dryText = (plan) => {
  const module = plan[PLAN_MODULE] || '<name>',
    dir = pluginDirOf(plan[PLAN_OUT], module),
    doc_path = plan[PLAN_DOC]
      ? resolve(plan[PLAN_DOC])
      : join(dir, 'web0.' + module + '.js')
  return [
    'cargo: ' + cargoArgv(plan).join(' '),
    'plugin: ' + join(dir, artName(module, plan[PLAN_OS])),
    'js-doc: ' + doc_path
  ].join('\n')
}
