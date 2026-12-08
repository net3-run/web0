// The machine a script runs on, as the tools name it.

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
  }

export const // The `target_os` of the host, '' on a machine that is no build host.
  hostOs = () => HOST_OS_MAP[process.platform] ?? '',
  hostTriple = () =>
    HOST_TRIPLE_MAP[process.platform + '-' + process.arch] ?? ''
