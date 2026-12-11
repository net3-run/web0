// The startup script of the desktop pet (1306): it opens the pet window as
// the first window of the app, keeps the process alive while the pet is out,
// and answers the page with the settings window, the feed and the exit. The
// tray half of the card waits on the plugin module of the startup script.
import { arg_li, exit, keepAlive, name } from 'web0:app'
import {
  MODE_NORMAL,
  MODE_PET,
  bounds,
  boundsSet,
  close,
  onHostMsg,
  open,
  send,
} from 'web0:window'

const SELFTEST = arg_li.includes('--selftest')

name('web0 pet')

// The pet holds the app: closing every window leaves the process up, and the
// quit of the interface ends it (1604).
keepAlive(true)

const pet = await open({
  url: SELFTEST ? 'index.html?selftest' : 'index.html',
  title: 'web0 pet',
  mode: MODE_PET,
  width: 220,
  height: 220,
  // The pet is smaller than the default least window: the least size is a
  // switch of the ask.
  min_width: 16,
  min_height: 16,
  x: 640,
  y: 420,
  cap_li: ['win:read', 'win:write', 'win:shape', 'msg:host'],
})
console.log('PET_FIRST_WINDOW', typeof pet, SELFTEST ? 'selftest' : 'live')

let settings = null

onHostMsg('settings', async () => {
  if (settings !== null) {
    return
  }
  settings = await open({
    url: 'index.html?settings',
    title: 'web0 pet settings',
    mode: MODE_NORMAL,
    width: 280,
    height: 200,
    min_width: 16,
    min_height: 16,
    x: 960,
    y: 420,
    cap_li: ['win:read', 'win:write', 'msg:host'],
  })
  console.log('PET_SETTINGS_OPEN')
  if (!SELFTEST) {
    return
  }
  // The second window takes a write and reads it back: the bounds of the
  // main script and the UI thread agree.
  await boundsSet({ x: 980, y: 430, width: 280, height: 200 }, settings)
  const b = await bounds(settings)
  console.log('PET_SETTINGS_BOUNDS', b.x === 980 && b.y === 430, b.width === 280, JSON.stringify(b))
})

onHostMsg('settings-close', () => {
  if (settings === null) {
    return
  }
  close(settings)
  settings = null
  console.log('PET_SETTINGS_CLOSED')
  if (SELFTEST) {
    // The pet keeps the process: the last window of the settings pair is
    // gone, and the app is still here.
    setTimeout(() => console.log('PET_STILL_ALIVE'), 800)
  }
})

onHostMsg('feed', (from, data) => {
  send(pet, 'feed', data)
  console.log('PET_FEED', JSON.stringify(data))
})

onHostMsg('quit', () => {
  console.log('PET_MAIN_DONE')
  exit(0)
})

if (SELFTEST) {
  setTimeout(() => {
    console.log('PET_FAIL:timeout')
    exit(1)
  }, 9000)
}
