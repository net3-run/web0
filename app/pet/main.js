// The startup script of the desktop pet (1306): it opens the pet window as
// the first window of the app, puts the tray in the status bar, and answers
// the page with the settings window, the feed and the exit. The tray is a
// plugin of the startup script (1609), and it is what keeps the app up while
// no window is out (1604).
import { arg_li, exit, keepAlive, loadPlugin, name } from 'web0:app'
import {
  MODE_NORMAL,
  MODE_PET,
  bounds,
  boundsSet,
  close,
  on,
  onHostMsg,
  open,
  send
} from 'web0:window'

const SELFTEST = arg_li.includes('--selftest'),
  // The worker example waits on the engine: `--worker` asks the page for
  // it, where a build runs a thread of its own.
  WORKER = arg_li.includes('--worker'),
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
  TRAY_ICON = 16,
  TRAY_COLOR = [0x8e, 0xca, 0xe6, 0xff],
  MENU_MODE = 'mode',
  MENU_SETTINGS = 'settings',
  MENU_FEED = 'feed',
  MENU_QUIT = 'quit',
  SELFTEST_TIMEOUT_MS = 9000,
  SELFTEST_QUIT_MS = 4600,
  STILL_ALIVE_MS = 800

name('web0 pet')

// The pet holds the app: closing every window leaves the process up, and the
// tray menu ends it (1604).
keepAlive(true)

// A plugin is loaded before any window opens: the startup script names it,
// and the import binds the functions to the host-side plugin context (1609).
await loadPlugin(['tray'])
const { create, iconSet, menuSet, onClick, rm } = await import('web0:tray')

const pet = await open({
  url: 'index.html' + (SELFTEST ? '?selftest' : WORKER ? '?worker' : ''),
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
  cap_li: ['win:read', 'win:write', 'win:shape', 'msg:host']
})
console.log('PET_FIRST_WINDOW', typeof pet, SELFTEST ? 'selftest' : 'live')

let settings_win = null,
  opening = false,
  settings_open_count = 0,
  alive_logged = false,
  passthrough = false,
  tray = null,
  tray_id = 0,
  quitting = false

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
    cap_li: ['msg:host']
  })
  opening = false
  ++settings_open_count
  console.log('PET_SETTINGS_OPEN', settings_open_count)
  // The title bar closes the settings window without a message: the closed
  // event frees the handle for the next open.
  on(
    ['closed'],
    () => {
      settings_win = null
      console.log('PET_SETTINGS_GONE')
    },
    settings_win
  )
  if (!SELFTEST) {
    return
  }
  // The second window takes a write and reads it back: the bounds of the
  // main script and the UI thread agree.
  await boundsSet(
    {
      x: SETTINGS_MOVED_X,
      y: SETTINGS_MOVED_Y,
      width: SETTINGS_WIDTH,
      height: SETTINGS_HEIGHT
    },
    settings_win
  )
  const b = await bounds(settings_win)
  console.log(
    'PET_SETTINGS_BOUNDS',
    b.x === SETTINGS_MOVED_X && b.y === SETTINGS_MOVED_Y,
    b.width === SETTINGS_WIDTH,
    JSON.stringify(b)
  )
}

// The page and the tray ask for the same window: one window at a time.
const settingsAsk = () => {
  if (settings_win !== null || opening) {
    return
  }
  settingsOpen()
}

// The pet color as the dot of the status bar: 16x16 RGBA rows, top first,
// and the corners stay clear.
const iconBytes = () => {
  const rgba = new Uint8Array(TRAY_ICON * TRAY_ICON * 4),
    center = (TRAY_ICON - 1) / 2,
    radius = TRAY_ICON / 2 - 1
  for (let y = 0; y < TRAY_ICON; ++y) {
    for (let x = 0; x < TRAY_ICON; ++x) {
      const dx = x - center,
        dy = y - center
      if (dx * dx + dy * dy > radius * radius) {
        continue
      }
      rgba.set(TRAY_COLOR, (y * TRAY_ICON + x) * 4)
    }
  }
  return rgba
}

// One item toggles the passthrough: the mark shows what the menu switched.
const menuSetTray = () =>
  menuSet(tray_id, [
    { id: MENU_MODE, title: '鼠标穿透', checked: passthrough },
    { id: MENU_SETTINGS, title: '设置' },
    { id: MENU_FEED, title: '喂食' },
    { separator: true },
    { id: MENU_QUIT, title: '退出' }
  ])

const modeSet = async (on) => {
  passthrough = on
  send(pet, 'mode', { passthrough: on })
  await menuSetTray()
  console.log('PET_MODE', on)
}

const feedSend = (data) => {
  send(pet, 'feed', data)
  console.log('PET_FEED', JSON.stringify(data))
}

// The one exit of the app: the tray menu, the control bar and the selftest
// all end here, and the icon goes before the process does.
const appQuit = async () => {
  if (quitting) {
    return
  }
  quitting = true
  if (tray !== null) {
    await rm(tray)
    tray = null
    console.log('PET_TRAY_RM')
  }
  console.log('PET_MAIN_DONE')
  exit(0)
}

// The click of a menu row answers its id; the button of the icon answers an
// empty string.
const trayClick = (id) => {
  switch (id) {
    case MENU_MODE:
      modeSet(!passthrough)
      return
    case MENU_SETTINGS:
      settingsAsk()
      return
    case MENU_FEED:
      feedSend({ berries: 1 })
      return
    case MENU_QUIT:
      appQuit()
      return
  }
}

// The icon, the menu and the callback are one setup: the automation checks
// that each call came back, and the click of the menu stays manual.
const traySetup = async () => {
  tray = await create()
  tray_id = tray.id()
  await iconSet(tray_id, iconBytes(), TRAY_ICON, TRAY_ICON)
  await menuSetTray()
  onClick(tray_id, trayClick)
  console.log('PET_TRAY_CREATED', tray_id > 0)
  console.log('PET_TRAY_MENU', MENU_MODE, MENU_SETTINGS, MENU_FEED, MENU_QUIT)
}

onHostMsg('settings', () => {
  settingsAsk()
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

// The control bar of the page switched the mode: the tray mark follows it,
// and the page gets no echo of its own ask.
onHostMsg('mode', async (_from, data) => {
  passthrough = Boolean(data.passthrough)
  await menuSetTray()
  console.log('PET_MODE', passthrough)
})

onHostMsg('feed', (_from, data) => {
  feedSend(data)
})

onHostMsg('quit', () => {
  appQuit()
})

await traySetup()

if (SELFTEST) {
  setTimeout(() => {
    console.log('PET_FAIL:timeout')
    exit(1)
  }, SELFTEST_TIMEOUT_MS)
  // The selftest ends through the same function the tray menu calls, so the
  // icon goes and the process leaves cleanly.
  setTimeout(() => {
    appQuit()
  }, SELFTEST_QUIT_MS)
}
