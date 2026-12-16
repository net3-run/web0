// The interrupt case of the reload of 2005: a `reload` that lands while the
// run that is up executes JavaScript tears its stack. The termination
// exception is uncatchable by JavaScript — it unwinds past the implicit catch
// of the module body — so the entry of the run is never rejected and no
// `Done` of it comes late: where the entry that would follow does not
// compile, the refusal keeps that run up, its ticks go on, and the client
// does not quit.
//
//   bun test/client/interrupt_entry_fixture.mjs
//
// WEB0_APP names another client, WEB0_SITE another site directory.
import { mkdirSync, writeFileSync } from 'node:fs'
import { quitChild, spawnClient } from './client_proc.mjs'

const DIR = process.env.WEB0_SITE ?? '/tmp/web0_2005/interrupt'

// The entry that is in a spin when the `reload` lands: `await null` hands the
// turn to the microtask checkpoint of the start, the spin holds it for three
// seconds, and the ticks of the run can fire only once it is over.
const busy = (t) => `import { open } from 'web0:window'

const TITLE = '${t}'
setInterval(() => console.log('tick:' + TITLE), 50)
open({ url: '/index.html', title: TITLE, width: 320, height: 200 })
console.log('busy:' + TITLE)
await null
const end = Date.now() + 3000
while (Date.now() < end) {}
console.log('ready:' + TITLE)
`
// The entry that the run that follows takes: plain, so the wait on it is short.
const plain = (t) => `import { open } from 'web0:window'

const TITLE = '${t}'
setInterval(() => console.log('tick:' + TITLE), 50)
open({ url: '/index.html', title: TITLE, width: 320, height: 200 })
console.log('ready:' + TITLE)
`
// The entry that does not compile: an unclosed template literal.
const bad = `import { open } from 'web0:window'

console.log('ready:' + 'B'
`

// The lines of one scenario carry the verdict of its structural assertion: a
// tick of the run before may not come back once its stop printed the summary
// of the module cache (1901), or once the run that follows said ready.
const scenario = () => {
  const state = { stopped: false, ready: false, fail: null }
  state.onLine = (line) => {
    if (line === 'host: module cache:') {
      state.stopped = true
    } else if (line === 'host: ready:B') {
      state.ready = true
    } else if (line === 'host: tick:A' && (state.stopped || state.ready)) {
      state.fail =
        state.fail ?? 'a tick of the run that is over came back: ' + line
    }
  }
  return state
}

// The exit of the client before the quit ladder of the scenario is its own
// failure exit: 1601 ends a failed entry with a 1 (2005).
const watchExit = (child, st, state) => {
  child.on('exit', (code) => {
    if (!state.quitting && code !== 0 && code !== null) {
      st.fail = st.fail ?? 'the client exited with ' + code + ' before the quit'
    }
  })
}

let child = null

const run = async () => {
  mkdirSync(DIR, { recursive: true })
  writeFileSync(DIR + '/index.html', '<!doctype html><body>x</body>')

  // One: the refusal. The `reload` lands in the spin, the entry that would
  // follow does not compile, and the run that is up stays — its ticks go on,
  // and the client does not quit. Fixed, the next reload runs the new entry.
  {
    writeFileSync(DIR + '/main.js', busy('A'))
    const st = scenario()
    const [spawned, wait, tail] = spawnClient(DIR, st.onLine)
    child = spawned
    const exit_state = { quitting: false }
    watchExit(child, st, exit_state)
    await wait((l) => l === 'host: busy:A', 'waiting the spin of the first run')
    writeFileSync(DIR + '/main.js', bad)
    child.stdin.write('reload\n')
    const why = await wait(
      (l) => l.startsWith('host: reload refused'),
      'waiting the refusal'
    )
    console.log('refused: ' + why)
    // The wait above matches only a line that lands after it is set: one more
    // tick is the run that is up, alive. A client that quit on the rejection
    // the interrupt caused ends here in a timeout or an exit instead.
    await wait(
      (l) => l === 'host: tick:A',
      'the run that is up stopped ticking'
    )
    if (child.exitCode !== null) {
      throw new Error('the client quit on a refusal that kept the run')
    }
    console.log('the run that is up keeps ticking after the refusal')
    writeFileSync(DIR + '/main.js', plain('B'))
    child.stdin.write('reload\n')
    await wait((l) => l === 'host: ready:B', 'waiting ready:B after the fix')
    if (st.fail) {
      throw new Error(st.fail + '\n' + tail())
    }
    exit_state.quitting = true
    quitChild(child)
    const code = await Promise.race([
      new Promise((r) => child.on('exit', r)),
      new Promise((r) => setTimeout(() => r(null), 15_000))
    ])
    console.log('one: the refusal kept the run, the fix ran, exit ' + code)
  }

  // Two: the pass. The same spin, and the entry on disk is good: the precheck
  // ends the run that is up within its own turn — its ticks stop — and the
  // run that follows answers.
  {
    writeFileSync(DIR + '/main.js', busy('A'))
    const st = scenario()
    const [spawned, wait, tail] = spawnClient(DIR, st.onLine)
    child = spawned
    const exit_state = { quitting: false }
    watchExit(child, st, exit_state)
    await wait((l) => l === 'host: busy:A', 'waiting the spin of the first run')
    writeFileSync(DIR + '/main.js', plain('B'))
    child.stdin.write('reload\n')
    await wait((l) => l === 'host: ready:B', 'waiting ready:B')
    // The run that follows keeps its own ticks: one more line of it, past the
    // stop of the run before, and the reader of the lines has watched every
    // tick of the run before on the way.
    await wait(
      (l) => l === 'host: tick:B',
      'the run that follows keeps ticking'
    )
    if (st.fail) {
      throw new Error(st.fail + '\n' + tail())
    }
    exit_state.quitting = true
    quitChild(child)
    const code = await Promise.race([
      new Promise((r) => child.on('exit', r)),
      new Promise((r) => setTimeout(() => r(null), 15_000))
    ])
    console.log(
      'two: the pass ended the run before, the run followed, exit ' + code
    )
  }

  console.log('ok: the interrupt cases hold')
}

run().catch((e) => {
  console.error('FAIL ' + e.message)
  if (child) {
    quitChild(child)
  }
  process.exit(1)
})
