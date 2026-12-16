// The page of the desktop pet (1306): the canvas pet drags its own window
// through pointer events, the control bar asks the startup script for the
// settings window and the exit, and the passthrough switch hands the mouse
// to the desktop under the transparent area. The page also keeps the channel
// of the two pages and runs a small task in a worker of its own.
import {
  cap,
  drag,
  move,
  onMsg,
  open,
  postHost,
  self,
  shapeSet,
} from 'web0:window'

const SELFTEST = location.search.includes('selftest'),
  HIT_CHECK_MS = 100,
  FEED_MS = 1200,
  BOB_MS = 420,
  BOB_PX = 3,
  ALPHA_HIT = 16,
  BC_NAME = 'web0-pet',
  WORKER_TASK = 100,
  SELFTEST_SETTINGS_MS = 600,
  SELFTEST_CLOSE_MS = 1300,
  SELFTEST_REOPEN_MS = 2100,
  SELFTEST_CLOSE_AGAIN_MS = 2700,
  SELFTEST_FEED_MS = 3300

// The handle of this page's window: `self()` is synchronous, and every
// window call names its window first (1303).
const win = self(),
  canvas = document.getElementById('pet'),
  ctx = canvas.getContext('2d'),
  mode_btn = document.getElementById('mode'),
  settings_btn = document.getElementById('settings'),
  quit_btn = document.getElementById('quit'),
  bc = new BroadcastChannel(BC_NAME),
  // The engine of this build stops on a CHECK in the first thread of a
  // worker, so the example waits behind the switch of the URL until the
  // engine runs one (`--worker` of the startup script).
  worker_on = location.search.includes('worker'),
  worker = worker_on ? new Worker('worker.js', { type: 'module' }) : null

let base = [0, 0],
  down = null,
  passthrough = false,
  fed_until = 0,
  hit_at = 0,
  bob = 0,
  bc_pong = 0

const petHit = (x, y) => {
  const dpr = devicePixelRatio || 1,
    pixel = ctx.getImageData((x * dpr) | 0, (y * dpr) | 0, 1, 1).data
  return pixel[3] > ALPHA_HIT
}

const emitStatus = () =>
  bc.postMessage({
    kind: 'pet-status',
    passthrough,
    fed: performance.now() < fed_until,
  })

const setPassthrough = async (on) => {
  const changed = on !== passthrough
  passthrough = on
  await shapeSet(win, { accept_events: !on, forward_mouse: on })
  mode_btn.textContent = on ? '穿透' : '互动'
  if (changed) {
    emitStatus()
  }
}

// The pet: a bobbing body with two eyes, over the transparency of the
// window. The alpha of the canvas is the hit test of the passthrough.
const draw = (now) => {
  bob = Math.sin(now / BOB_MS) * BOB_PX
  const w = canvas.width / (devicePixelRatio || 1),
    h = canvas.height / (devicePixelRatio || 1),
    cx = w / 2,
    cy = h / 2 - 8 + bob,
    r = Math.min(w, h) / 3
  ctx.setTransform(devicePixelRatio || 1, 0, 0, devicePixelRatio || 1, 0, 0)
  ctx.clearRect(0, 0, w, h)
  const fed = now < fed_until
  ctx.beginPath()
  ctx.arc(cx, cy, r, 0, Math.PI * 2)
  ctx.fillStyle = fed ? '#ffd166' : '#8ecae6'
  ctx.fill()
  ctx.fillStyle = '#222'
  ctx.beginPath()
  ctx.arc(cx - r / 3, cy - r / 5, r / 8, 0, Math.PI * 2)
  ctx.arc(cx + r / 3, cy - r / 5, r / 8, 0, Math.PI * 2)
  ctx.fill()
  ctx.strokeStyle = '#222'
  ctx.lineWidth = 2
  ctx.beginPath()
  ctx.arc(cx, cy + r / 5, r / (fed ? 2.4 : 3.4), fed ? 0 : 0.15 * Math.PI,
          fed ? Math.PI : 0.85 * Math.PI)
  ctx.stroke()
  requestAnimationFrame(draw)
}

const fitCanvas = () => {
  const dpr = devicePixelRatio || 1
  canvas.width = innerWidth * dpr
  canvas.height = innerHeight * dpr
}

// A drag moves the window by the delta of the pointer; the platform that
// cannot place a window takes the gesture of the system instead.
const onDown = (e) => {
  if (e.target !== canvas || e.button !== 0 || !e.isPrimary) {
    return
  }
  // The screen point and the point inside the content differ by the origin
  // of the window: the drag needs no round trip to the window service.
  base = [e.screenX - e.clientX, e.screenY - e.clientY]
  down = [e.screenX, e.screenY]
  canvas.setPointerCapture?.(e.pointerId)
  if (!cap.move) {
    drag(win)
  }
}

const onMove = (e) => {
  if (down !== null) {
    move(win, base[0] + (e.screenX - down[0]),
         base[1] + (e.screenY - down[1]))
    return
  }
  if (!passthrough) {
    return
  }
  // The hit test reads a pixel of the canvas: a move stream checks it at
  // most once in a while instead of once per event.
  const now = performance.now()
  if (now - hit_at < HIT_CHECK_MS) {
    return
  }
  hit_at = now
  if (petHit(e.clientX, e.clientY)) {
    setPassthrough(false)
  }
}

const onUp = () => {
  down = null
}

mode_btn.addEventListener('click', async () => {
  await setPassthrough(!passthrough)
  // The tray mark follows the bar: the startup script moves it, and the page
  // gets no echo of its own ask.
  postHost('mode', { passthrough })
})
settings_btn.addEventListener('click', () => {
  postHost('settings')
})
quit_btn.addEventListener('click', () => {
  postHost('quit')
})

// The tray menu and the control bar share one switch of the mode.
onMsg('mode', (_from, data) => {
  setPassthrough(Boolean(data.passthrough))
})

onMsg('feed', (_from, data) => {
  fed_until = performance.now() + FEED_MS
  emitStatus()
  console.log('PET_PAGE_FED', JSON.stringify(data))
})

// The settings page asks for the status when it opens and answers every
// update: the first answer is the proof of the channel between the two pages.
bc.onmessage = ({ data }) => {
  if (data.kind === 'hello') {
    emitStatus()
    return
  }
  if (data.kind !== 'pong') {
    return
  }
  if (bc_pong === 0) {
    console.log('PET_BC_PONG', data.count)
  }
  ++bc_pong
}

// The small task of the worker, where the engine starts one.
if (worker !== null) {
  worker.onmessage = ({ data }) => {
    console.log('PET_WORKER_OK', data)
    worker.terminate()
  }
  worker.postMessage({ n: WORKER_TASK })
}

// The channel and the worker hold a service of the browser: the page lets
// both go when the window goes, so the exit of the app is not held back.
addEventListener('pagehide', () => {
  bc.close()
  worker?.terminate()
})

addEventListener('resize', fitCanvas)
addEventListener('pointerdown', onDown)
addEventListener('pointermove', onMove)
addEventListener('pointerup', onUp)
addEventListener('pointercancel', onUp)

fitCanvas()
requestAnimationFrame(draw)

console.log('PET_PAGE_OPEN', typeof open)
console.log('PET_PAGE_CAP', cap.move, cap.transparent)

if (SELFTEST) {
  if (worker === null) {
    // The marker of a build that cannot start a worker: the rest of the
    // selftest has no thread of its own to run the example on.
    console.log('PET_WORKER_SKIP')
  }
  // Two asks in one tick: the startup script opens one window for both.
  setTimeout(() => {
    postHost('settings')
    postHost('settings')
  }, SELFTEST_SETTINGS_MS)
  setTimeout(() => postHost('settings-close'), SELFTEST_CLOSE_MS)
  setTimeout(() => postHost('settings'), SELFTEST_REOPEN_MS)
  setTimeout(() => postHost('settings-close'), SELFTEST_CLOSE_AGAIN_MS)
  setTimeout(() => postHost('feed', { berries: 3 }), SELFTEST_FEED_MS)
  // The exit of the selftest runs through the tray menu function of the
  // startup script, so no quit ask comes from here.
}
