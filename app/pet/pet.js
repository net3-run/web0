// The page of the desktop pet (1306): the canvas pet drags its own window
// through pointer events, the control bar asks the startup script for the
// settings window and the exit, and the passthrough switch hands the mouse
// to the desktop under the transparent area.
import {
  cap,
  drag,
  move,
  onMsg,
  open,
  postHost,
  shapeSet,
} from 'web0:window'

const SELFTEST = location.search.includes('selftest'),
  HIT_CHECK_MS = 100,
  FEED_MS = 1200,
  BOB_MS = 420,
  BOB_PX = 3,
  ALPHA_HIT = 16,
  SELFTEST_SETTINGS_MS = 600,
  SELFTEST_CLOSE_MS = 1300,
  SELFTEST_REOPEN_MS = 2100,
  SELFTEST_CLOSE_AGAIN_MS = 2700,
  SELFTEST_FEED_MS = 3300,
  SELFTEST_QUIT_MS = 4300

const canvas = document.getElementById('pet'),
  ctx = canvas.getContext('2d'),
  mode_btn = document.getElementById('mode'),
  settings_btn = document.getElementById('settings'),
  quit_btn = document.getElementById('quit')

let base = [0, 0],
  down = null,
  passthrough = false,
  fed_until = 0,
  hit_at = 0,
  bob = 0

const petHit = (x, y) => {
  const dpr = devicePixelRatio || 1,
    pixel = ctx.getImageData((x * dpr) | 0, (y * dpr) | 0, 1, 1).data
  return pixel[3] > ALPHA_HIT
}

const setPassthrough = async (on) => {
  passthrough = on
  await shapeSet({ accept_events: !on, forward_mouse: on })
  mode_btn.textContent = on ? '穿透' : '互动'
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
    drag()
  }
}

const onMove = (e) => {
  if (down !== null) {
    move(base[0] + (e.screenX - down[0]), base[1] + (e.screenY - down[1]))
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
})
settings_btn.addEventListener('click', () => {
  postHost('settings')
})
quit_btn.addEventListener('click', () => {
  postHost('quit')
})

onMsg('feed', (_from, data) => {
  fed_until = performance.now() + FEED_MS
  console.log('PET_PAGE_FED', JSON.stringify(data))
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
  // Two asks in one tick: the startup script opens one window for both.
  setTimeout(() => {
    postHost('settings')
    postHost('settings')
  }, SELFTEST_SETTINGS_MS)
  setTimeout(() => postHost('settings-close'), SELFTEST_CLOSE_MS)
  setTimeout(() => postHost('settings'), SELFTEST_REOPEN_MS)
  setTimeout(() => postHost('settings-close'), SELFTEST_CLOSE_AGAIN_MS)
  setTimeout(() => postHost('feed', { berries: 3 }), SELFTEST_FEED_MS)
  setTimeout(() => postHost('quit'), SELFTEST_QUIT_MS)
}
