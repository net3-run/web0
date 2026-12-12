// The watch of a plugin build: a debounce around a build, the client of the
// page, and the signals that end it (0309).

import { existsSync, watch } from 'node:fs'
import { stat } from 'node:fs/promises'
import { join } from 'node:path'
import {
  PLAN_CLIENT,
  PLAN_MANIFEST,
  PLAN_SRC,
  PLAN_TOUCHED,
  buildOnce
} from './pluginBuild.js'

export const // A trigger waits `delay` unless another one comes first; a trigger during
  // a build is one more round once it ends.
  LOOP_TRIGGER = 0,
  LOOP_STOP = 1,
  WATCH_DELAY = 150,
  // A signal or a stopped watcher settles the wait of the watch.
  TIMER_DEFAULT = [setTimeout, clearTimeout]

// A debounce around a build. Returns [trigger, stop].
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

// Watches `path`; a change calls `on_change` with the file it names, '' for
// the path itself.
export const watchOf = (path, is_recursive, on_change) =>
  watch(path, { recursive: is_recursive }, (_event, file) =>
    on_change(file ?? '')
  )

// The modification time of a path, NaN where it is gone: a deletion is a
// change of its own.
const mtimeOf = async (path) => {
  try {
    return (await stat(path)).mtimeMs
  } catch {
    return NaN
  }
}

// Starts the client of a watch: the shell of the machine runs the command.
export const clientStart = (client) =>
  client
    ? Bun.spawn(
        process.platform === 'win32'
          ? ['cmd', '/c', client]
          : ['/bin/sh', '-c', client],
        { stdin: 'inherit', stdout: 'inherit', stderr: 'inherit' }
      )
    : null

// Stops a client: SIGTERM, then SIGKILL after a grace.
export const clientStop = async (proc) => {
  if (!proc) return
  proc.kill('SIGTERM')
  const timer = setTimeout(() => proc.kill('SIGKILL'), 2000)
  await proc.exited
  clearTimeout(timer)
}

const CLIENT = [clientStart, clientStop]

// Watches the sources of a plugin, rebuilds on a change and restarts the
// client after a build that worked. Resolves when a signal ends it.
export const watchRun = async (
  plan,
  watch_of = watchOf,
  client_li = CLIENT
) => {
  const [client_start, client_stop] = client_li
  let proc = null,
    stopped = false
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
    await client_stop(proc)
    // The signal that ends the watch has stopped the client already, and the
    // build in flight starts none.
    if (stopped) return
    proc = client_start(plan[PLAN_CLIENT])
  }
  const [trigger, stop] = buildLoop(build, WATCH_DELAY)
  // The sources a build touched are no change of the user's: the event of the
  // touch is no reason to build again.
  const sourceOf = async (file) => {
    if (file && watchIgnore(file)) return
    const touched = plan[PLAN_TOUCHED]
    if (
      file &&
      touched &&
      (await mtimeOf(join(plan[PLAN_SRC], file))) <= touched
    )
      return
    trigger()
  }
  const watcher_li = []
  if (existsSync(plan[PLAN_SRC]))
    watcher_li.push(watch_of(plan[PLAN_SRC], true, sourceOf))
  if (existsSync(plan[PLAN_MANIFEST]))
    watcher_li.push(watch_of(plan[PLAN_MANIFEST], false, trigger))
  const done = new Promise((done_resolve) => {
    const cleanup = async () => {
      stopped = true
      stop()
      for (const watcher of watcher_li) watcher.close()
      await client_stop(proc)
      done_resolve()
    }
    process.once('SIGINT', cleanup)
    process.once('SIGTERM', cleanup)
  })
  await build()
  await done
}
