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
  on,
  onHostMsg,
  open,
  send,
} from 'web0:window'

const SELFTEST = arg_li.includes('--selftest'),
  PET_WIDTH = 220,
  PET_HEIGHT = 220,
  PET_MIN = 16,
  PET_X = 640,
  PET_Y = 420,
  SETTINGS_WIDTH = 280,
  SETTINGS_HEIGHT = 200,
  SETTINGS_X = 960,
  SETTINGS_Y = 420,
  SETTINGS_MOVED_X = 980,
  SETTINGS_MOVED_Y = 430,
  SELFTEST_TIMEOUT_MS = 9000,
  STILL_ALIVE_MS = 800

name('web0 pet')

// The pet holds the app: closing every window leaves the process up, and the
// quit of the interface ends it (1604).
keepAlive(true)

const pet = await open({
  url: SELFTEST ? 'index.html?selftest' : 'index.html',
  title: 'web0 pet',
  mode: MODE_PET,
  width: PET_WIDTH,
  height: PET_HEIGHT,
  // The pet is smaller than the default least window: the least size is a
  // switch of the ask.
  min_width: PET_MIN,
  min_height: PET_MIN,
  x: PET_X,
  y: PET_Y,
  cap_li: ['win:read', 'win:write', 'win:shape', 'msg:host'],
})
console.log('PET_FIRST_WINDOW', typeof pet, SELFTEST ? 'selftest' : 'live')

let settings_win = null,
  opening = false,
  settings_open_count = 0,
  alive_logged = false

// The settings window is a page of its own: no pet and no control bar, so
// the grant of `win:shape` belongs to the pet window alone.
const settingsOpen = async () => {
  opening = true
  settings_win = await open({
    url: 'settings.html',
    title: 'web0 pet settings',
    mode: MODE_NORMAL,
    width: SETTINGS_WIDTH,
    height: SETTINGS_HEIGHT,
    min_width: PET_MIN,
    min_height: PET_MIN,
    x: SETTINGS_X,
    y: SETTINGS_Y,
    cap_li: ['msg:host'],
  })
  opening = false
  ++settings_open_count
  console.log('PET_SETTINGS_OPEN', settings_open_count)
  // The title bar closes the settings window without a message: the closed
  // event frees the handle for the next open.
  on(['closed'], () => {
    settings_win = null
    console.log('PET_SETTINGS_GONE')
  }, settings_win)
  if (!SELFTEST) {
    return
  }
  // The second window takes a write and reads it back: the bounds of the
  // main script and the UI thread agree.
  await boundsSet({
    x: SETTINGS_MOVED_X,
    y: SETTINGS_MOVED_Y,
    width: SETTINGS_WIDTH,
    height: SETTINGS_HEIGHT,
  }, settings_win)
  const b = await bounds(settings_win)
  console.log('PET_SETTINGS_BOUNDS',
              b.x === SETTINGS_MOVED_X && b.y === SETTINGS_MOVED_Y,
              b.width === SETTINGS_WIDTH, JSON.stringify(b))
}

onHostMsg('settings', async () => {
  // A second ask that lands while the first window opens is the same ask.
  if (settings_win !== null || opening) {
    return
  }
  await settingsOpen()
})

onHostMsg('settings-close', () => {
  if (settings_win === null) {
    return
  }
  // The handle stays until the closed event, so a close that takes a moment
  // cannot let a second window in.
  close(settings_win)
  console.log('PET_SETTINGS_CLOSED')
  if (SELFTEST && !alive_logged) {
    alive_logged = true
    // The pet keeps the process: the last window of the settings pair is
    // gone, and the app is still here.
    setTimeout(() => console.log('PET_STILL_ALIVE'), STILL_ALIVE_MS)
  }
})

onHostMsg('feed', (_from, data) => {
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
  }, SELFTEST_TIMEOUT_MS)
}
