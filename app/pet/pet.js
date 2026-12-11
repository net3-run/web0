// The page of the desktop pet (1306): the canvas pet drags its own window
// through pointer events, the control bar asks the startup script for the
// settings window and the exit, and the passthrough switch hands the mouse
// to the desktop under the transparent area.
import {
  bounds,
  cap,
  drag,
  move,
  onMsg,
  open,
  postHost,
  shapeSet,
} from 'web0:window'

const SELFTEST = location.search.includes('selftest')

const canvas = document.getElementById('pet'),
  ctx = canvas.getContext('2d'),
  mode_btn = document.getElementById('mode'),
  settings_btn = document.getElementById('settings'),
  quit_btn = document.getElementById('quit'),
  close_btn = document.getElementById('close')

let base = [0, 0],
  down = null,
  passthrough = false,
  fed_until = 0,
  bob = 0

const syncBase = async () => {
  const b = await bounds()
  base = [b.x, b.y]
}

const petHit = (x, y) => {
  const dpr = devicePixelRatio || 1,
    pixel = ctx.getImageData((x * dpr) | 0, (y * dpr) | 0, 1, 1).data
  return pixel[3] > 16
}

const setPassthrough = async (on) => {
  passthrough = on
  await shapeSet({ accept_events: !on, forward_mouse: on })
  mode_btn.textContent = on ? '穿透' : '互动'
}

// The pet: a bobbing body with two eyes, over the transparency of the
// window. The alpha of the canvas is the hit test of the passthrough.
const draw = (now) => {
  bob = Math.sin(now / 420) * 3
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
  if (e.target !== canvas) {
    return
  }
  down = [e.screenX, e.screenY]
  canvas.setPointerCapture?.(e.pointerId)
  if (!cap.move) {
    drag()
  }
}
const onMove = async (e) => {
  if (down === null) {
    if (passthrough && petHit(e.clientX, e.clientY)) {
      await setPassthrough(false)
    }
    return
  }
  move(base[0] + (e.screenX - down[0]), base[1] + (e.screenY - down[1]))
}
const onUp = async () => {
  if (down === null) {
    return
  }
  down = null
  await syncBase()
}

mode_btn.addEventListener('click', () => {
  setPassthrough(!passthrough)
})
settings_btn.addEventListener('click', () => {
  postHost('settings')
})
quit_btn.addEventListener('click', () => {
  postHost('quit')
})
close_btn.addEventListener('click', () => {
  postHost('settings-close')
})

onMsg('feed', (channel, data) => {
  fed_until = performance.now() + 1200
  console.log('PET_PAGE_FED', JSON.stringify(data))
})
onMsg('mode', (channel, data) => {
  console.log('PET_PAGE_MODE', JSON.stringify(data))
})

addEventListener('resize', fitCanvas)
addEventListener('pointerdown', onDown)
addEventListener('pointermove', onMove)
addEventListener('pointerup', onUp)
addEventListener('pointercancel', onUp)

fitCanvas()
requestAnimationFrame(draw)
await syncBase()

console.log('PET_PAGE_OPEN', typeof open)
console.log('PET_PAGE_CAP', cap.move, cap.transparent)

if (SELFTEST) {
  setTimeout(() => postHost('settings'), 700)
  setTimeout(() => postHost('settings-close'), 1700)
  setTimeout(() => postHost('feed', { berries: 3 }), 2700)
  setTimeout(() => postHost('quit'), 3700)
}
