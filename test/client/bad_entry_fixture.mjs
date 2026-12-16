// The broken-entry case of the reload of 2005: an entry that does not compile
// keeps the run that is up — after the refusal it still ticks, and the client
// does not quit — with an error on the standard output. Fixed and reloaded,
// the new entry runs.
//
//   bun test/client/bad_entry_fixture.mjs
//
// WEB0_APP names another client, WEB0_SITE another site directory.
import { mkdirSync, writeFileSync } from 'node:fs'
import { quitChild, spawnClient } from './client_proc.mjs'

const DIR = process.env.WEB0_SITE ?? '/tmp/web0_2005/badentry'

const good = (t) => `import { open } from 'web0:window'

const TITLE = '${t}'
setInterval(() => console.log('tick:' + TITLE), 50)
open({ url: '/index.html', title: TITLE, width: 320, height: 200 })
console.log('ready:' + TITLE)
`
// The entry that does not compile: an unclosed template literal.
const bad = `import { open } from 'web0:window'

const TITLE = 'B'
console.log('ready:' + TITLE
`

let child = null

const run = async () => {
  mkdirSync(DIR, { recursive: true })
  writeFileSync(DIR + '/index.html', '<!doctype html><body>x</body>')
  writeFileSync(DIR + '/main.js', good('A'))
  const [spawned, wait] = spawnClient(DIR)
  child = spawned
  await wait((l) => l === 'host: ready:A', 'waiting the first start')
  console.log('first start ok (ready:A)')

  // The entry that does not compile: the run that is up stays.
  writeFileSync(DIR + '/main.js', bad)
  child.stdin.write('reload\n')
  const why = await wait(
    (l) => l.startsWith('host: reload refused'),
    'waiting the refusal'
  )
  console.log('bad entry refused: ' + why)
  // The wait above only matches a line that lands after the refusal: one
  // more tick is the run that is up, alive. A run that died ends here in a
  // timeout instead.
  await wait((l) => l === 'host: tick:A', 'the run that is up stopped ticking')
  if (child.exitCode !== null) {
    throw new Error('the client quit on an entry that does not compile')
  }
  console.log('the old run keeps ticking after the refusal')

  // Fixed: the next reload runs the new entry.
  writeFileSync(DIR + '/main.js', good('B'))
  child.stdin.write('reload\n')
  await wait((l) => l === 'host: ready:B', 'waiting ready:B after the fix')
  console.log('reload after the fix ok (ready:B)')

  quitChild(child)
  const code = await Promise.race([
    new Promise((r) => child.on('exit', r)),
    new Promise((r) => setTimeout(() => r(null), 15_000))
  ])
  console.log('ok: bad entry kept the run, the fixed entry ran, exit ' + code)
}

run().catch((e) => {
  console.error('FAIL ' + e.message)
  if (child) {
    quitChild(child)
  }
  process.exit(1)
})
