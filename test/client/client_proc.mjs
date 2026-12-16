// The client process the reload fixtures of 2005 share: the spawn with the
// piped stdin, the stdout cut into lines as they land, the waiters on the
// lines, the quit ladder and the RSS reading.
//
// The stderr never mixes into the stdout line buffer: a LOG line torn into a
// ready: line would lie to the waiters and pollute the tail. It is drained
// all the same — a stderr pipe nobody reads would fill up and hang the
// client on its next line.
import { spawn, execSync } from 'node:child_process'
import { join } from 'node:path'
import { hostTriple } from '../../lib/host.js'
import { buildPlan } from '../../script/lib/build.js'
import { OPT_IS_DRY, featureLi } from '../../script/lib/gnRun.js'

// The client of the default build of this tree, where the build key of the
// pinned tag puts it; the dev build shares the directory. `WEB0_APP` names
// another one.
const [, plan] = await buildPlan(hostTriple(), featureLi([]), [
  [OPT_IS_DRY, true]
])

export const APP =
  process.env.WEB0_APP ??
  join(plan.out_dir, 'web0.app', 'Contents', 'MacOS', 'web0')

// What spawnClient answers, by position.
export const CHILD = 0,
  WAIT = 1,
  TAIL = 2

// Spawns the client in `dir` with `--test main.js`. `onLine` hears every
// stdout line as it is cut. `wait` hears, and resolves with, the first line
// that lands after the call and matches; nothing already on the wire matches.
// `tail` names what the client has said lately, stdout and stderr, for the
// diagnostics of a timeout.
export const spawnClient = (dir, onLine) => {
  const waiters = []
  let out = ''
  let err = ''
  const child = spawn(APP, ['--test', 'main.js'], {
    cwd: dir,
    stdio: ['pipe', 'pipe', 'pipe']
  })
  // A `WEB0_APP` that names no executable fails here, before any line: a
  // clear FAIL instead of the bare stack of an unhandled `error`.
  child.on('error', (err) => {
    console.error(
      'FAIL: the client did not start from ' + APP + ': ' + err.message
    )
    process.exit(1)
  })
  const tail = () =>
    'stdout tail:\n' + out.slice(-500) + '\nstderr tail:\n' + err.slice(-500)
  child.stdout.setEncoding('utf8')
  child.stdout.on('data', (chunk) => {
    out += chunk
    let at
    while ((at = out.indexOf('\n')) >= 0) {
      const line = out.slice(0, at)
      out = out.slice(at + 1)
      for (let w = 0; w < waiters.length;) {
        if (!waiters[w].match(line)) {
          ++w
          continue
        }
        const waiter = waiters.splice(w, 1)[0]
        clearTimeout(waiter.timer)
        waiter.resolve(line)
      }
      if (onLine) {
        onLine(line)
      }
    }
  })
  child.stderr.setEncoding('utf8')
  child.stderr.on('data', (chunk) => (err += chunk))
  const wait = (match, why) =>
    new Promise((resolve, reject) => {
      const timer = setTimeout(
        () => reject(new Error('timeout ' + why + '; tail:\n' + tail())),
        10_000
      )
      waiters.push({ match, resolve, timer })
    })
  return [child, wait, tail]
}

// The quit Apple Event first, as the e2e discipline asks; a client spawned by
// direct exec ignores it (pre-existing, the quit probe of 2005), so the child
// is ended from here, the signal up, SIGKILL last.
export const quitChild = (child) => {
  if (child.exitCode !== null || child.killed) {
    return
  }
  try {
    execSync('osascript -e \'tell application id "org.web0.client" to quit\'', {
      timeout: 5_000,
      stdio: 'ignore'
    })
  } catch {}
  setTimeout(() => {
    if (child.exitCode === null) child.kill('SIGTERM')
  }, 2_000)
  setTimeout(() => {
    if (child.exitCode === null) child.kill('SIGKILL')
  }, 8_000)
}

// The resident set of the client, in KB.
export const rssOf = (pid) =>
  Number(
    execSync('ps -o rss= -p ' + pid)
      .toString()
      .trim()
  )
