// The settings window of the desktop pet (1306): a panel of its own, apart
// from the pet and its control bar. The close button asks the startup script
// to take the window down; the window needs no shape capability.
import { postHost } from 'web0:window'

const close_btn = document.getElementById('close')

close_btn.addEventListener('click', () => {
  postHost('settings-close')
})

console.log('PET_SETTINGS_PAGE')
