// The `sysinfo` plugin for the page in a plain browser: a fake that walks on
// its own, so the page is built and screenshotted before the client runs.
// It follows the contract of the plugin, which mirrors sampler.rs:
//   info()                     the header, read once
//   cpu()                      { cpu_li, cpu, load }: the usage of every core
//                              as a buffer of floats, of the whole, the loads
//   memory()                   { memory, swap, disk_li }, in bytes
//   net_li()                   every interface, its rates in bytes a second
//   temperature_li(), fan_li()
//   all()                      every getter above at once, and `proc_count`
//   process_li(sort_by, text)  the process table, sorted by 'cpu' | 'memory' |
//                              'name' | 'pid' and filtered by name or pid
//   process_detail(pid)        what the table leaves out of a process, null
//                              when it is gone
//   unavailable_li()           the lists this platform does not give
//   watch(kind, ms, onChange)  pushes what the getter `kind` returns every
//                              `ms` milliseconds; the plugin pushes off the
//                              thread of the page, the fake stands in with a
//                              timer; an id
//   unwatch(id)

const CORE_COUNT = 10,
  TOTAL_MEM = 32 * 2 ** 30,
  TOTAL_SWAP = 4 * 2 ** 30,
  TOTAL_DISK = 460 * 2 ** 30,
  PROC_NAME_LI = [
    'web0',
    'WindowServer',
    'chrome',
    'node',
    'cargo',
    'bun',
    'clippy-driver',
    'rustc',
    'finder',
    'coreaudiod',
    'zsh',
    'ninja',
    'clang++',
    'launchd',
    'mds',
    'sysmond',
    'postgres',
    'docker',
    'skia',
    'tauri-driver',
    'code',
    'git',
    'sshd',
    'akd'
  ],
  PROC_CMP = {
    cpu: (a, b) => b.cpu - a.cpu,
    memory: (a, b) => b.memory - a.memory,
    name: (a, b) => {
      const x = a.name.toLowerCase(),
        y = b.name.toLowerCase()
      return x < y ? -1 : x > y ? 1 : 0
    },
    pid: (a, b) => a.pid - b.pid
  },
  rand = (lo, hi) => lo + Math.random() * (hi - lo),
  walk = (value, lo, hi, step) =>
    Math.min(hi, Math.max(lo, value + rand(-step, step))),
  core_li = Array.from({ length: CORE_COUNT }, () => rand(0.02, 0.2)),
  proc_data_li = PROC_NAME_LI.map((name, idx) => ({
    pid: 100 + idx * 37,
    name,
    cpu: rand(0, 0.12),
    memory: rand(2e6, 3.2e8),
    status: idx % 5 ? 'sleep' : 'run',
    run_time: Math.round(rand(10, 90000))
  })),
  net_data_li = [
    { name: 'en0', recv_rate: 8e5, send_rate: 6e4 },
    { name: 'utun3', recv_rate: 2e3, send_rate: 1e3 },
    { name: 'lo0', recv_rate: 4e4, send_rate: 4e4 }
  ],
  disk = { read_rate: 3e6, write_rate: 1.2e6, available: 0 },
  state = { mem_used: 9.2e9, disk_used: rand(2.4e11, 2.9e11) },
  // Every reading moves a little: what a round of the plugin is.
  round = () => {
    for (const [idx, core] of core_li.entries())
      core_li[idx] = walk(core, 0.01, 0.98, 0.08)
    for (const net of net_data_li) {
      net.recv_rate = walk(net.recv_rate, 0, 6e6, net.recv_rate * 0.4 + 2e4)
      net.send_rate = walk(net.send_rate, 0, 2e6, net.send_rate * 0.4 + 1e4)
    }
    for (const proc of proc_data_li) {
      proc.cpu = walk(proc.cpu, 0, 0.9, 0.03)
      proc.memory = walk(proc.memory, 1e6, 1.2e9, 2e6)
    }
    state.mem_used = walk(state.mem_used, 2e9, 2.4e10, 4e7)
    state.disk_used = walk(state.disk_used, 2e11, 3.2e11, 4e8)
    disk.read_rate = walk(disk.read_rate, 0, 8e7, 3e6)
    disk.write_rate = walk(disk.write_rate, 0, 4e7, 1.5e6)
    disk.available = TOTAL_DISK - state.disk_used
  }

export const is_fake = true,
  info = () => ({
    name: 'Darwin',
    kernel: '25.2.0',
    os_version: '26.2',
    host_name: 'demo.local',
    arch: 'arm64',
    boot_time: Math.round(Date.now() / 1000 - 3 * 86400 - 4 * 3600),
    cpu: 'Apple M2 Max',
    core_count: CORE_COUNT
  }),
  cpu = () => ({
    // A buffer, as the plugin hands a zero-copy one over.
    cpu_li: Float32Array.from(core_li),
    cpu: core_li.reduce((sum, core) => sum + core, 0) / CORE_COUNT,
    load: [2.1, 1.7, 1.4]
  }),
  memory = () => ({
    memory: {
      total: TOTAL_MEM,
      used: state.mem_used,
      available: TOTAL_MEM - state.mem_used
    },
    swap: { total: TOTAL_SWAP, used: 3e8, available: TOTAL_SWAP - 3e8 },
    disk_li: [
      {
        name: '/dev/disk3s5',
        mount: '/',
        kind: 'APFS',
        total: TOTAL_DISK,
        available: disk.available,
        read_rate: disk.read_rate,
        write_rate: disk.write_rate
      }
    ]
  }),
  net_li = () => net_data_li.map((net) => ({ ...net })),
  temperature_li = () => [
    { label: 'CPU core', temperature: 42 + rand(0, 18), max: 105 },
    { label: 'GPU die', temperature: 38 + rand(0, 12), max: 105 }
  ],
  // No platform gives the fans through `sysinfo`.
  fan_li = () => [],
  process_li = (sort_by, text) => {
    const cmp = PROC_CMP[sort_by] ?? PROC_CMP.memory,
      needle = (text ?? '').trim().toLowerCase()
    return proc_data_li
      .filter(
        (proc) =>
          !needle ||
          proc.name.toLowerCase().includes(needle) ||
          String(proc.pid).includes(needle)
      )
      .sort(cmp)
  },
  process_detail = (pid) => {
    const proc = proc_data_li.find((proc) => proc.pid === pid)
    if (!proc) return null
    return {
      ...proc,
      cmd: '/usr/local/bin/' + proc.name + ' --demo',
      exe: '/usr/local/bin/' + proc.name,
      cwd: '/Users/demo',
      parent_pid: 211,
      read_rate: rand(0, 2e6),
      write_rate: rand(0, 1e6),
      virtual_memory: proc.memory * 4,
      start_time: Math.round(Date.now() / 1000) - proc.run_time,
      accumulated_cpu_time: Math.round(proc.run_time * proc.cpu)
    }
  },
  all = () => ({
    ...cpu(),
    ...memory(),
    net_li: net_li(),
    temperature_li: temperature_li(),
    fan_li: fan_li(),
    proc_count: proc_data_li.length
  }),
  // No platform gives the fans through `sysinfo`. `?absent=temperature_li,…`
  // plays the part of a platform that leaves more lists out.
  unavailable_li = () => [
    ...new Set([
      'fan_li',
      ...(new URLSearchParams(location.search).get('absent')?.split(',') ?? [])
    ])
  ]

// The names a watch may run.
const GETTER = { info, cpu, memory, net_li, temperature_li, fan_li, all }

export const watch = (kind, ms, onChange) =>
    setInterval(() => {
      round()
      onChange(GETTER[kind]())
    }, ms),
  unwatch = (id) => clearInterval(id)
