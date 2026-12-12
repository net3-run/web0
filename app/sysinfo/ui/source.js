// The data of the panel. In the client it is the `sysinfo` plugin; in a plain
// browser, where `web0:` does not resolve, it is a fake that walks on its own,
// so the page is built and screenshotted before the client runs. The contract
// both follow is written at the top of the fake.

let mod

try {
  mod = await import('web0:sysinfo')
} catch {
  mod = await import('./mock.js')
}

export default mod
