// 20 reloads of a windowless script: the rebuild of the isolate alone, no
// windows and no pages. The RSS here is the runtime side of 2005 §二.3; the
// creep of mem_fixture is the page cache of the windows it opens.
//
//   bun test/client/mem_nowin.mjs
//
// WEB0_APP names another client, WEB0_SITE another site directory.
import { mkdirSync, writeFileSync } from 'node:fs'
import { quitChild, rssOf, spawnClient } from './client_proc.mjs'

const DIR = process.env.WEB0_SITE ?? '/tmp/web0_2005/nowin'
const ROUNDS = 20

const mainText = (t) => `import { keepAlive } from 'web0:app'

keepAlive(true)
const TITLE = '${t}'
setInterval(() => console.log('tick:' + TITLE), 50)
console.log('ready:' + TITLE)
`

let child = null

const run = async () => {
  mkdirSync(DIR, { recursive: true })
  writeFileSync(DIR + '/main.js', mainText('A'))
  const [spawned, wait] = spawnClient(DIR)
  child = spawned
  await wait((l) => l === 'host: ready:A', 'waiting the first start')
  const rss0 = rssOf(child.pid)
  const rss_li = []
  for (let round = 1, title = 'B'; round <= ROUNDS; ++round) {
    writeFileSync(DIR + '/main.js', mainText(title))
    child.stdin.write('reload\n')
    await wait((l) => l === 'host: ready:' + title, 'waiting ready:' + title)
    rss_li.push(rssOf(child.pid))
    title = title === 'B' ? 'A' : 'B'
  }
  console.log(
    'windowless rss: first ' +
      rss0 +
      ' KB, after ' +
      ROUNDS +
      ' reloads ' +
      rss_li[ROUNDS - 1] +
      ' KB, growth ' +
      (rss_li[ROUNDS - 1] - rss0) +
      ' KB'
  )
  console.log('rss_li: [' + rss_li.join(', ') + ']')
  quitChild(child)
  await Promise.race([
    new Promise((r) => child.on('exit', r)),
    new Promise((r) => setTimeout(() => r(null), 15_000))
  ])
  console.log('ok: ' + ROUNDS + ' reloads measured')
}

run().catch((e) => {
  console.error('FAIL ' + e.message)
  if (child) {
    quitChild(child)
  }
  process.exit(1)
})
