#!/usr/bin/env -S bun
// Builds a plugin crate, places the dynamic library where the host looks for
// it, and writes the JSDoc stub of its page module (0309).

import { existsSync, watch } from 'node:fs'
import {
  copyFile,
  mkdir,
  readFile,
  readdir,
  rm,
  utimes,
  writeFile
} from 'node:fs/promises'
import { tmpdir } from 'node:os'
import { basename, dirname, join, resolve } from 'node:path'
import { argTake, errExit, optOf } from '../lib/arg.js'
import cmdRun from '../lib/cmd.js'
import { hostOs, hostTriple } from '../lib/host.js'
import { docText } from './lib/pluginDoc.js'
import {
  metaMerge,
  metaParse,
  metaPlugin,
  metaPluginLi
} from './lib/pluginMeta.js'

const USAGE =
  'usage: bun script/pluginBuild.js [--target <triple>] [--release] [--watch]\n' +
  '       [--manifest-path <dir>] [--out <dir>] [--js-doc <path>]\n' +
  '       [--module <name>] [--no-copy] [--client <cmd>] [--dry-run]'

// The exit codes of a build: the arguments, the target, cargo, the metadata,
// the artifact and the file system.
export const ERR_ARGS = 1,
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
  // The module name of a plugin is the name of its module of JS.
  NAME_RE = /^[a-z_][a-z0-9_]*$/,
  TRIPLE_RE = /^[a-z0-9_]+(-[a-z0-9_.]+){1,3}$/,
  WATCH_DELAY = 150,
  // A signal or a stopped watcher settles the wait of the watch.
  TIMER_DEFAULT = [setTimeout, clearTimeout]

// The OS a target triple builds for, as `PathOf` branches.
export const targetOs = (triple) =>
    triple.includes('windows')
      ? 'win'
      : triple.includes('android')
        ? 'android'
        : triple.includes('ios')
          ? 'mac'
          : triple.includes('darwin')
            ? 'mac'
            : triple.includes('linux')
              ? 'linux'
              : '',
  // The name of the library in the directory of the host.
  artName = (module, os) =>
    os === 'win'
      ? 'web0_' + module + '.dll'
      : 'libweb0_' + module + '.' + (os === 'mac' ? 'dylib' : 'so'),
  // The directory of one plugin under the output directory: an output that
  // already ends with `plugin/<module>` is the directory of the plugin.
  pluginDirOf = (out, module) => {
    const base = resolve(out),
      tail = join('plugin', module)
    return base.endsWith(tail) ? base : join(base, tail)
  },
  // The records the macros wrote, where a build that did not re-expand them
  // answers nothing.
  metaTextOf = async (path) => {
    try {
      return await readFile(path, 'utf8')
    } catch {
      return ''
    }
  },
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
  // The cdylib of a compiler-artifact line of the crate built.
  artifactOf = (out, manifest) => {
    for (const line of out.split('\n')) {
      if (!line.startsWith('{')) continue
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
    const [code, out] = await cmdRun(
      ['cargo', 'metadata', '--no-deps', '--format-version', '1'],
      plan[PLAN_MANIFEST_DIR]
    )
    if (code !== 0) return ''
    let data
    try {
      data = JSON.parse(out)
    } catch {
      return ''
    }
    const package_li = data.packages ?? [],
      target_dir = data.target_directory
    if (!target_dir) return ''
    // The lib name of the package, which differs from the module name of
    // the page.
    const lib = package_li
      .flatMap((pkg) => pkg.targets ?? [])
      .filter((target) => (target.kind ?? []).includes('cdylib'))
      .find((target) => target.name)?.name
    if (!lib) return ''
    const profile = plan[PLAN_RELEASE] ? 'release' : 'debug',
      file =
        plan[PLAN_OS] === 'win'
          ? lib + '.dll'
          : 'lib' + lib + '.' + (plan[PLAN_OS] === 'mac' ? 'dylib' : 'so'),
      // A cross build puts the artifact under `target/<triple>/<profile>`,
      // a host build under `target/<profile>`; older cargo laid a cross
      // build out flat, so both candidates stay in the search.
      dir_li = plan[PLAN_TARGET]
        ? [
            join(target_dir, plan[PLAN_TARGET], profile),
            join(target_dir, profile)
          ]
        : [join(target_dir, profile)]
    return join(
      dir_li.find((d) => existsSync(join(d, file))) ?? dir_li[0],
      file
    )
  }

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
  if (target && !TRIPLE_RE.test(target))
    return [ERR_TARGET, 'not a target triple: ' + target]
  const os = target ? targetOs(target) : hostOs()
  if (!os)
    return [
      ERR_TARGET,
      'the target is not one of macOS, Linux, Windows, Android or iOS: ' +
        (target || process.platform)
    ]
  const out = resolve(optOf(opt_li, OPT_OUT) ?? join(manifest_dir, 'out')),
    module = optOf(opt_li, OPT_MODULE) ?? '',
    doc = optOf(opt_li, OPT_JS_DOC) ?? '',
    client = optOf(opt_li, OPT_CLIENT) ?? ''
  if (module && !NAME_RE.test(module))
    return [ERR_ARGS, 'not a module name: ' + module]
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
      join(tmpdir(), 'web0-plugin-' + process.pid, 'meta.txt'),
      join(manifest_dir, 'src'),
      os,
      optOf(opt_li, OPT_WATCH, false) === true
    ]
  ]
}

// Whether a watched path is one the build ignores: the output of cargo, the
// repository and the temporary files of an editor.
export const watchIgnore = (path) => {
  const part_li = path.split(/[\\/]+/)
  return part_li.some(
    (part) =>
      part === 'target' ||
      part === '.git' ||
      part === 'node_modules' ||
      part.endsWith('~') ||
      part.endsWith('.swp') ||
      part.endsWith('.tmp')
  )
}

// A debounce around a build: a trigger waits `delay` unless another one comes
// first, and a trigger during a build is one more round once it ends.
// Returns [trigger, stop].
export const buildLoop = (run, delay, timer = TIMER_DEFAULT) => {
  const [set, clear] = timer
  let timer_id = null,
    running = false,
    again = false,
    stopped = false
  const fire = async () => {
    timer_id = null
    running = true
    do {
      again = false
      await run()
    } while (again && !stopped)
    running = false
  }
  return [
    () => {
      if (stopped) return
      if (running) {
        again = true
        return
      }
      if (timer_id !== null) clear(timer_id)
      timer_id = set(fire, delay)
    },
    () => {
      stopped = true
      if (timer_id !== null) clear(timer_id)
      timer_id = null
    }
  ]
}

// The source files of the crate, for the build that must re-expand the
// macros.
const rsLiOf = async (dir) => {
  const out = []
  let entry_li
  try {
    entry_li = await readdir(dir, { withFileTypes: true })
  } catch {
    return out
  }
  for (const entry of entry_li) {
    const path = join(dir, entry.name)
    if (entry.isDirectory()) out.push(...(await rsLiOf(path)))
    else if (entry.name.endsWith('.rs')) out.push(path)
  }
  return out
}

// Builds once, places the artifact and writes the JSDoc. Returns [0, what]
// or [code, message].
export const buildOnce = async (plan) => {
  const manifest = plan[PLAN_MANIFEST],
    manifest_dir = plan[PLAN_MANIFEST_DIR],
    meta_path = plan[PLAN_META],
    env = { ...process.env, WEB0_META_OUT: meta_path }
  await mkdir(dirname(meta_path), { recursive: true })
  // The records of the last build are no part of this one.
  await rm(meta_path, { force: true })
  const [cargo_code, cargo_out] = await cmdRun(
    cargoArgv(plan),
    manifest_dir,
    false,
    env
  )
  if (cargo_code !== 0)
    return [
      ERR_CARGO,
      'cargo exited with ' + cargo_code + ': ' + cargo_out.trim()
    ]
  let text = await metaTextOf(meta_path)
  if (text.trim() === '') {
    // Cargo does not re-run a macro of a crate whose sources did not change:
    // touching them makes the next build write the records again.
    for (const path of await rsLiOf(plan[PLAN_SRC])) {
      const now = new Date()
      await utimes(path, now, now)
    }
    const [again_code, again_out] = await cmdRun(
      cargoArgv(plan),
      manifest_dir,
      false,
      env
    )
    if (again_code !== 0)
      return [
        ERR_CARGO,
        'cargo exited with ' + again_code + ': ' + again_out.trim()
      ]
    text = await metaTextOf(meta_path)
  }
  if (text.trim() === '')
    return [ERR_META, 'the macros wrote no record: check WEB0_META_OUT']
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
    await mkdir(dirname(doc_path), { recursive: true })
    await writeFile(
      doc_path,
      docText(metaPlugin(record_li, name), name, module)
    )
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

// Starts the client of a watch: the shell of the machine runs the command.
const clientStart = (client) =>
  client
    ? Bun.spawn(
        process.platform === 'win32'
          ? ['cmd', '/c', client]
          : ['/bin/sh', '-c', client],
        { stdin: 'inherit', stdout: 'inherit', stderr: 'inherit' }
      )
    : null

// Stops a client: SIGTERM, then SIGKILL after a grace.
const clientStop = async (proc) => {
  if (!proc) return
  proc.kill('SIGTERM')
  const timer = setTimeout(() => proc.kill('SIGKILL'), 2000)
  await proc.exited
  clearTimeout(timer)
}

// Watches the sources of a plugin, rebuilds on a change and restarts the
// client after a build that worked. Resolves when a signal ends it.
export const watchRun = async (plan) => {
  let proc = null
  const build = async () => {
    const [code, out] = await buildOnce(plan)
    if (code !== 0) {
      console.error('✗ [' + code + '] ' + out)
      // The client of the last build stays: a broken edit keeps the page on
      // the library that works.
      return
    }
    const [name, module, art_path, doc_path] = out
    console.log(
      'plugin ' +
        name +
        ': ' +
        (art_path || '(--no-copy)') +
        '\njs-doc: ' +
        doc_path
    )
    await clientStop(proc)
    proc = clientStart(plan[PLAN_CLIENT])
  }
  const [trigger, stop] = buildLoop(build, WATCH_DELAY)
  const watcher_li = []
  for (const path of [plan[PLAN_SRC], plan[PLAN_MANIFEST]]) {
    if (!existsSync(path)) continue
    watcher_li.push(
      watch(path, { recursive: path === plan[PLAN_SRC] }, (_event, file) => {
        if (file && watchIgnore(String(file))) return
        trigger()
      })
    )
  }
  const done = new Promise((done_resolve) => {
    const cleanup = async () => {
      stop()
      for (const watcher of watcher_li) watcher.close()
      await clientStop(proc)
      done_resolve()
    }
    process.once('SIGINT', cleanup)
    process.once('SIGTERM', cleanup)
  })
  await build()
  await done
}

if (import.meta.main) {
  const [opt_li] = argTake(SPEC, USAGE),
    [plan_code, plan] = planOf(opt_li)
  if (plan_code !== 0) errExit(plan_code, plan)
  if (plan[PLAN_DRY]) {
    console.log(dryText(plan))
    process.exit(0)
  }
  if (plan[PLAN_WATCH]) {
    await watchRun(plan)
    process.exit(0)
  }
  const [code, out] = await buildOnce(plan)
  if (code !== 0) errExit(code, out)
  const [name, module, art_path, doc_path] = out
  console.log('plugin ' + name + ' (web0:' + module + ')')
  if (art_path) console.log('artifact: ' + art_path)
  console.log('js-doc: ' + doc_path)
}
