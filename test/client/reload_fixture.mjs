// The hot reload acceptance fixture of 2005: spawn the dev client with piped
// stdin, rewrite main.js (title A <-> B, one nonce per round), send `reload`,
// time the wait for the new ready line, N rounds.
//
//   bun test/client/reload_fixture.mjs 10
//
// WEB0_APP names another client, WEB0_SITE another site directory; both
// default to the dev build and a site under /tmp.
//
// The assertions are structural:
// - every tick carries the nonce of its run, so a tick of a run that is over
//   is known by its number alone, whatever the titles say;
// - the run before stops at its precheck, and its stop prints the module
//   cache summary line of 1901 in the test mode. No tick of it may arrive
//   after that line — the run is stopped, its timers are gone — and none
//   after the new ready line;
// - between the `reload` line and that summary line, the ticks of the run
//   before are counted and recorded, never asserted: the count is a timing
//   property — the line waits on a busy UI thread for longer than a tick
//   period, and the ticks in the window are the ones the pipe already held
//   (the precheck stops the run within its own turn, so nothing of it ticks
//   past that; a page cannot stretch the drain, whose `CloseAll` goes
//   straight to the native close).
// The durations are recorded, never asserted (a wall clock under load lies,
// see 2104).
import { mkdirSync, writeFileSync } from 'node:fs'
import { quitChild, spawnClient } from './client_proc.mjs'

const DIR = process.env.WEB0_SITE ?? '/tmp/web0_2005/reload'
const ROUNDS = Number(process.argv[2] ?? 10)

const mainText = (nonce, title) => `import { open } from 'web0:window'
import { name as setName, allow as setAllow } from 'web0:app'

// The calls of the first window are part of the check: after a reload the
// policy rewinds, and they answer here as at the first start (2005).
setName('dev-fixture')
setAllow('https://fixture.example', [])
const TITLE = '${title}'
const NONCE = ${nonce}
setInterval(() => console.log('tick:' + NONCE), 50)
open({ url: '/index.html', title: TITLE, width: 320, height: 200 })
console.log('ready:' + TITLE)
`

let fail = null
let child = null
let now_nonce = 0 // the nonce of the run whose ready came last
let sent_nonce = null // the nonce the `reload` on its way will produce
let stale = 0 // ticks of the run before, after the line went out
let stopped = false // the summary line of the run before came in

const onLine = (line) => {
  if (line.startsWith('host: tick:')) {
    const nonce = Number(line.slice('host: tick:'.length))
    if (nonce < now_nonce) {
      fail = fail ?? 'a tick of a run that is over came back: ' + line
    } else if (sent_nonce !== null && nonce < sent_nonce) {
      // A tick of the run before, after its stop was on the wire, is a run
      // that came back; before it, it is one that was already on the wire
      // when the reload went out.
      if (stopped) {
        fail = fail ?? 'the run before ticked past its own stop: ' + line
      } else {
        ++stale
      }
    }
  } else if (line.startsWith('host: module cache:')) {
    stopped = true
  }
}

const run = async () => {
  mkdirSync(DIR, { recursive: true })
  writeFileSync(DIR + '/index.html', '<!doctype html><body>x</body>')
  writeFileSync(DIR + '/main.js', mainText(0, 'A'))
  const [spawned, wait, tail] = spawnClient(DIR, onLine)
  child = spawned
  let quitting = false
  child.on('exit', (code) => {
    if (!quitting && code !== 0) {
      fail = fail ?? 'the client exited with ' + code
    }
  })
  await wait((l) => l === 'host: ready:A', 'waiting the first start')
  console.log('first start ok (ready:A)')

  const ms_li = []
  for (let nonce = 1, title = 'B'; nonce <= ROUNDS; ++nonce) {
    writeFileSync(DIR + '/main.js', mainText(nonce, title))
    sent_nonce = nonce
    stale = 0
    stopped = false
    child.stdin.write('reload\n')
    const t0 = performance.now()
    await wait((l) => l === 'host: ready:' + title, 'waiting ready:' + title)
    const ms = Math.round(performance.now() - t0)
    ms_li.push(ms)
    now_nonce = nonce
    sent_nonce = null
    if (fail) {
      break
    }
    console.log(
      'round ' +
        nonce +
        ': ready:' +
        title +
        ' in ' +
        ms +
        ' ms, ' +
        stale +
        ' stale tick(s) of the run before'
    )
    title = title === 'B' ? 'A' : 'B'
  }
  quitting = true
  quitChild(child)
  const code = await Promise.race([
    new Promise((r) => child.on('exit', r)),
    new Promise((r) => setTimeout(() => r(null), 15_000))
  ])
  if (fail) {
    console.error('FAIL: ' + fail + '\n' + tail())
    process.exit(1)
  }
  const sorted = [...ms_li].sort((a, b) => a - b)
  console.log(
    'ok: ' +
      ROUNDS +
      ' reloads, no tick of a run that is over, exit ' +
      code +
      '; per-round ms: [' +
      ms_li.join(', ') +
      '] p50 ' +
      sorted[Math.floor((sorted.length - 1) / 2)] +
      ' max ' +
      sorted[sorted.length - 1]
  )
}

run().catch((err) => {
  console.error('FAIL: ' + err.message)
  if (child) {
    quitChild(child)
  }
  process.exit(1)
})
