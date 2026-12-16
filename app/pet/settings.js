// The settings window of the desktop pet (1306): a panel of its own, apart
// from the pet and its control bar. The close button asks the startup script
// to take the window down. The channel asks the pet for its status when the
// window opens and answers every update with a pong carrying a count.
import { postHost } from 'web0:window'

const BC_NAME = 'web0-pet',
  close_btn = document.getElementById('close'),
  status_el = document.getElementById('status'),
  bc = new BroadcastChannel(BC_NAME)

let pong_count = 0,
  status_count = 0

bc.onmessage = ({ data }) => {
  if (data.kind !== 'pet-status') {
    return
  }
  ++status_count
  status_el.textContent = '宠物：' + (data.passthrough ? '穿透' : '互动') +
    (data.fed ? '，刚吃过' : '，等着喂') + '（更新 ' + status_count + '）'
  bc.postMessage({ kind: 'pong', count: ++pong_count })
  if (status_count === 1) {
    console.log('PET_BC_STATUS', JSON.stringify(data))
  }
}

bc.postMessage({ kind: 'hello' })

close_btn.addEventListener('click', () => {
  postHost('settings-close')
})

// The channel holds a service of the browser: the page closes it with the
// window, so the exit of the app is not held back.
addEventListener('pagehide', () => bc.close())

console.log('PET_SETTINGS_PAGE')
