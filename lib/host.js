// The machine a script runs on, and the target a build names.

const // `process.platform` -> the `target_os` of GN and gclient.
  HOST_OS_MAP = {
    darwin: 'mac',
    linux: 'linux',
    win32: 'win'
  },
  // `<platform>-<arch>` -> the Rust target triple of the host.
  HOST_TRIPLE_MAP = {
    'darwin-arm64': 'aarch64-apple-darwin',
    'darwin-x64': 'x86_64-apple-darwin',
    'linux-x64': 'x86_64-unknown-linux-gnu',
    'linux-arm64': 'aarch64-unknown-linux-gnu',
    'win32-x64': 'x86_64-pc-windows-msvc'
  },
  // The segment of a Rust target triple that names the OS -> the `target_os`
  // of GN.
  TRIPLE_OS_MAP = {
    darwin: 'mac',
    linux: 'linux',
    windows: 'win',
    ios: 'ios',
    android: 'android'
  },
  // The segment of a Rust target triple that names the CPU -> the `target_cpu`
  // of GN.
  CPU_MAP = { aarch64: 'arm64', x86_64: 'x64', armv7: 'arm', i686: 'x86' }

export const // The `target_os` of the host, '' on a machine that is no build host.
  hostOs = () => HOST_OS_MAP[process.platform] ?? '',
  // The Rust target triple of the host, '' on a machine that is no build
  // host.
  hostTriple = () =>
    HOST_TRIPLE_MAP[process.platform + '-' + process.arch] ?? '',
  // [target_os, target_cpu] of a Rust target triple, null when unknown.
  tripleLi = (triple) => {
    const [cpu, , os] = triple.split('-')
    return TRIPLE_OS_MAP[os] && CPU_MAP[cpu]
      ? [TRIPLE_OS_MAP[os], CPU_MAP[cpu]]
      : null
  }
