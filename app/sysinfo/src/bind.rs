//! What the page imports as `web0:sysinfo`: the readings of [`crate::sampler`]
//! turned into the values and buffers of the plugin SDK. The arithmetic stays
//! in the sampler; this file carries it across the boundary, and the watches
//! that push a round to the page off its thread.

use std::{
  collections::BTreeMap,
  mem::{size_of, size_of_val},
  sync::{
    Arc,
    atomic::{AtomicBool, AtomicU64, Ordering},
  },
  thread,
  time::{Duration, Instant},
};

use parking_lot::{Mutex, MutexGuard};
use web0_plugin::{
  Env, FromJs, JsChannel, JsError, JsFunction, JsType, OwnedBuf, ToJs, plugin,
  raw::{Slot, TAG_VALUE, Tag},
};

use crate::sampler::{self, ProcSort, Sample, Sampler, UNAVAILABLE_LI, proc_li};

// The readings the page pulls.

/// The system, the kernel, the host and the cpu, read once.
#[derive(Debug, Clone, PartialEq, Eq, FromJs, ToJs)]
pub struct Info {
  /// The name of the system, as the platform spells it.
  pub name: String,
  /// The version of the kernel.
  pub kernel: String,
  /// The version of the system.
  pub os_version: String,
  /// The name of the host.
  pub host_name: String,
  /// The architecture the client runs on.
  pub arch: String,
  /// The time the host started, in seconds since the epoch.
  pub boot_time: u64,
  /// The model of the cpu, as the platform spells it.
  pub cpu: String,
  /// The cores the host reads, at least one.
  pub core_count: u32,
}

/// Bytes of memory, the three of them agreeing.
#[derive(Debug, Clone, Copy, PartialEq, Eq, FromJs, ToJs)]
pub struct Mem {
  /// Bytes.
  pub total: u64,
  /// Bytes.
  pub used: u64,
  /// Bytes.
  pub available: u64,
}

/// The memory, the swap and the disks of one round.
#[derive(Debug, Clone, PartialEq, Eq, FromJs, ToJs)]
pub struct Memory {
  /// The memory of the host.
  pub memory: Mem,
  /// The swap of the host.
  pub swap: Mem,
  /// Every disk the host mounts.
  pub disk_li: Vec<Disk>,
}

/// One disk, its place and its rates.
#[derive(Debug, Clone, PartialEq, Eq, FromJs, ToJs)]
pub struct Disk {
  /// The name of the disk, as the platform spells it.
  pub name: String,
  /// The place the disk is mounted at.
  pub mount: String,
  /// The kind of the disk, as the platform spells it.
  pub kind: String,
  /// Bytes.
  pub total: u64,
  /// Bytes.
  pub available: u64,
  /// Bytes a second, between the last two reads.
  pub read_rate: u64,
  /// Bytes a second, between the last two reads.
  pub write_rate: u64,
}

/// One interface of the network, its rates in bytes a second.
#[derive(Debug, Clone, PartialEq, Eq, FromJs, ToJs)]
pub struct Net {
  /// The name of the interface, as the platform spells it.
  pub name: String,
  /// Bytes a second, between the last two reads.
  pub recv_rate: u64,
  /// Bytes a second, between the last two reads.
  pub send_rate: u64,
}

/// One sensor of temperature, as the platform reads it.
#[derive(Debug, Clone, PartialEq, FromJs, ToJs)]
pub struct Temperature {
  /// The label of the sensor, as the platform spells it.
  pub label: String,
  /// Degrees Celsius, where the platform reads one.
  pub temperature: Option<f64>,
  /// The hottest the sensor saw, where the platform reads one.
  pub max: Option<f64>,
}

/// One fan. `sysinfo` reads no fan, so the list stays empty on every platform.
#[derive(Debug, Clone, PartialEq, Eq, FromJs, ToJs)]
pub struct Fan {
  /// The label of the fan, as the platform spells it.
  pub label: String,
  /// Rounds a minute.
  pub speed: u32,
}

/// One row of the process table.
#[derive(Debug, Clone, PartialEq, FromJs, ToJs)]
pub struct Proc {
  /// The id of the process.
  pub pid: u32,
  /// The name of the program, as the platform spells it.
  pub name: String,
  /// A share of the whole machine, 0 to 1.
  pub cpu: f64,
  /// Bytes.
  pub memory: u64,
  /// What the platform calls the state of the process.
  pub status: String,
  /// Seconds the process has run.
  pub run_time: u64,
}

/// What the table leaves out of one process.
#[derive(Debug, Clone, PartialEq, Eq, FromJs, ToJs)]
pub struct ProcDetail {
  /// The id of the process.
  pub pid: u32,
  /// The name of the program, as the platform spells it.
  pub name: String,
  /// What the platform calls the state of the process.
  pub status: String,
  /// The command line, its parts joined by a space.
  pub cmd: String,
  /// The program, where the platform shows it.
  pub exe: String,
  /// The working directory, where the platform shows it.
  pub cwd: String,
  /// The process that started this one, where the platform shows it.
  pub parent_pid: Option<u32>,
  /// Bytes a second, between the last two reads.
  pub read_rate: u64,
  /// Bytes a second, between the last two reads.
  pub write_rate: u64,
  /// Bytes.
  pub virtual_memory: u64,
  /// Seconds since the epoch.
  pub start_time: u64,
  /// Seconds of every core together.
  pub accumulated_cpu_time: u64,
}

/// The shares of the cores, the share of the whole and the loads, as a watch
/// pushes them.
#[derive(Debug, Clone, PartialEq, FromJs, ToJs)]
pub struct Cpu {
  /// The share of every core, 0 to 1.
  pub cpu_li: Vec<f64>,
  /// The share of the whole machine, 0 to 1.
  pub cpu: f64,
  /// The load averages of the last 1, 5 and 15 minutes; zeros where the
  /// system has none.
  pub load: (f64, f64, f64),
}

/// The shares of the cores as the bytes of a `Float32Array`, with the share of
/// the whole and the loads.
#[derive(Debug, ToJs)]
pub struct CpuBuf {
  /// The share of every core, 0 to 1, as the bytes of floats: the page reads
  /// them as `new Float32Array(cpu_li.buffer)`.
  pub cpu_li: OwnedBuf,
  /// The share of the whole machine, 0 to 1.
  pub cpu: f64,
  /// The load averages of the last 1, 5 and 15 minutes; zeros where the
  /// system has none.
  pub load: (f64, f64, f64),
}

// The shape reads back as nothing: the bytes belong to the page once the value
// crossed, so only the `ToJs` derive runs, and the tag it needs is by hand.
impl JsType for CpuBuf {
  const TAG: Tag = TAG_VALUE;
  const NAME: &'static str = "CpuBuf";
}

/// Everything of one round, as a watch pushes it.
#[derive(Debug, Clone, PartialEq, FromJs, ToJs)]
pub struct All {
  /// The share of every core, 0 to 1.
  pub cpu_li: Vec<f64>,
  /// The share of the whole machine, 0 to 1.
  pub cpu: f64,
  /// The load averages of the last 1, 5 and 15 minutes; zeros where the
  /// system has none.
  pub load: (f64, f64, f64),
  /// The memory of the host.
  pub memory: Mem,
  /// The swap of the host.
  pub swap: Mem,
  /// Every disk the host mounts.
  pub disk_li: Vec<Disk>,
  /// Every interface of the network.
  pub net_li: Vec<Net>,
  /// Every sensor of temperature the platform reads.
  pub temperature_li: Vec<Temperature>,
  /// Every fan, which `sysinfo` reads on no platform.
  pub fan_li: Vec<Fan>,
  /// The rows the round keeps for the table.
  pub proc_count: u32,
}

/// Everything of one round, the shares of the cores as the bytes of a buffer
/// the host holds.
#[derive(Debug, ToJs)]
pub struct AllBuf {
  /// The share of every core, 0 to 1, as the bytes of floats: the page reads
  /// them as `new Float32Array(cpu_li.buffer)`.
  pub cpu_li: OwnedBuf,
  /// The share of the whole machine, 0 to 1.
  pub cpu: f64,
  /// The load averages of the last 1, 5 and 15 minutes; zeros where the
  /// system has none.
  pub load: (f64, f64, f64),
  /// The memory of the host.
  pub memory: Mem,
  /// The swap of the host.
  pub swap: Mem,
  /// Every disk the host mounts.
  pub disk_li: Vec<Disk>,
  /// Every interface of the network.
  pub net_li: Vec<Net>,
  /// Every sensor of temperature the platform reads.
  pub temperature_li: Vec<Temperature>,
  /// Every fan, which `sysinfo` reads on no platform.
  pub fan_li: Vec<Fan>,
  /// The rows the round keeps for the table.
  pub proc_count: u32,
}

// The shape reads back as nothing, as the one above.
impl JsType for AllBuf {
  const TAG: Tag = TAG_VALUE;
  const NAME: &'static str = "AllBuf";
}

// The state the exports read: one sampler of the host, and the round the
// getters answer from. Each has its own lock: a read of the host holds the
// sampler for as long as it takes, and the round is swapped in and out of a
// lock held for the copy of one `Arc`, so a watch reading the host never holds
// the round the page reads.

/// The sampler of the host. One sampler: the rates are differences between the
/// reads of one.
static SAMPLER: Mutex<Option<Sampler>> = Mutex::new(None);

/// The round the getters answer from: the last one the sampler read.
static ROUND: Mutex<Option<Arc<Sample>>> = Mutex::new(None);

/// The sampler, locked.
fn lock_sampler() -> MutexGuard<'static, Option<Sampler>> {
  SAMPLER.lock()
}

/// The round, locked.
fn lock_round() -> MutexGuard<'static, Option<Arc<Sample>>> {
  ROUND.lock()
}

/// The sampler, made on the first read of the host.
fn sampler_of(slot: &mut Option<Sampler>) -> Result<&mut Sampler, JsError> {
  if slot.is_none() {
    *slot = Some(Sampler::new().map_err(|error| JsError::error(error.to_string()))?);
  }
  // The branch above filled it when it was empty.
  slot
    .as_mut()
    .ok_or_else(|| JsError::error("the sampler is not read"))
}

/// The round of the getters: the last one read, or a first one read now. The
/// first read of the host waits out no interval, so the first getter of the
/// page pays for the read and not for a sleep it never asked for.
fn round_of() -> Result<Arc<Sample>, JsError> {
  if let Some(round) = lock_round().as_ref() {
    return Ok(Arc::clone(round));
  }
  let round = {
    let mut slot = lock_sampler();
    Arc::new(sampler_of(&mut slot)?.sample())
  };
  // A watch may have read the host while this read ran: the first round is the
  // one that stays, and this one is let go.
  let mut slot = lock_round();
  Ok(Arc::clone(slot.get_or_insert(round)))
}

/// Reads the host again and keeps the round for the getters. The shapes the
/// callers build come after the sampler is let go.
fn sample_round() -> Result<Arc<Sample>, JsError> {
  let round = {
    let mut slot = lock_sampler();
    Arc::new(sampler_of(&mut slot)?.sample())
  };
  *lock_round() = Some(Arc::clone(&round));
  Ok(round)
}

/// Reads what the sampler knows, without reading the host again.
fn with_sampler<R>(read: impl FnOnce(&Sampler) -> R) -> Result<R, JsError> {
  let mut slot = lock_sampler();
  Ok(read(sampler_of(&mut slot)?))
}

/// Reads from the round the getters answer from: the last one, or a first one
/// read now. No lock is held while `read` runs: the shapes it builds belong to
/// the page, and a watch reading the host waits on none of them.
fn with_round<R>(read: impl FnOnce(&Sample) -> Result<R, JsError>) -> Result<R, JsError> {
  let round = round_of()?;
  read(&round)
}

// The readings, carried from the shapes of the sampler to the shapes of the
// page.

/// The header, from what the sampler read once.
fn info_of(info: &sampler::Info) -> Info {
  Info {
    name: info.name.clone(),
    kernel: info.kernel.clone(),
    os_version: info.os_version.clone(),
    host_name: info.host_name.clone(),
    arch: info.arch.clone(),
    boot_time: info.boot_time,
    cpu: info.cpu.clone(),
    core_count: info.core_count as u32,
  }
}

/// The bytes of a memory, as the page reads them.
fn mem_of(mem: sampler::Memory) -> Mem {
  Mem {
    total: mem.total,
    used: mem.used,
    available: mem.available,
  }
}

/// The loads of a round, as three numbers.
fn load_of(round: &Sample) -> (f64, f64, f64) {
  (
    f64::from(round.load[0]),
    f64::from(round.load[1]),
    f64::from(round.load[2]),
  )
}

/// The shares of the cores, as numbers.
fn shares_li(round: &Sample) -> Vec<f64> {
  round.cpu_li.iter().map(|share| f64::from(*share)).collect()
}

/// One disk, as the page reads it.
fn disk_of(disk: &sampler::Disk) -> Disk {
  Disk {
    name: disk.name.clone(),
    mount: disk.mount.clone(),
    kind: disk.kind.clone(),
    total: disk.total,
    available: disk.available,
    read_rate: disk.read_rate,
    write_rate: disk.write_rate,
  }
}

/// One interface, as the page reads it.
fn net_of(net: &sampler::Net) -> Net {
  Net {
    name: net.name.clone(),
    recv_rate: net.recv_rate,
    send_rate: net.send_rate,
  }
}

/// The interfaces of a round.
fn net_li_of(round: &Sample) -> Vec<Net> {
  round.net_li.iter().map(net_of).collect()
}

/// One sensor, as the page reads it.
fn temperature_of(temperature: &sampler::Temperature) -> Temperature {
  Temperature {
    label: temperature.label.clone(),
    temperature: temperature.temperature.map(f64::from),
    max: temperature.max.map(f64::from),
  }
}

/// The sensors of a round.
fn temperature_li_of(round: &Sample) -> Vec<Temperature> {
  round.temperature_li.iter().map(temperature_of).collect()
}

/// The fans, which `sysinfo` reads on no platform.
fn fan_li() -> Vec<Fan> {
  Vec::new()
}

/// The memory, the swap and the disks of a round.
fn memory_of(round: &Sample) -> Memory {
  Memory {
    memory: mem_of(round.memory),
    swap: mem_of(round.swap),
    disk_li: round.disk_li.iter().map(disk_of).collect(),
  }
}

/// The shares of the cores as the bytes the host holds: the page allocates
/// them in its sandbox, the plugin fills them in place, and the value crosses
/// once (0305). The bytes are the floats of the machine itself, which a
/// `Float32Array` of the page reads as they are.
fn cpu_buf(env: &Env<'_>, cpu_li: &[f32]) -> Result<OwnedBuf, JsError> {
  let width = size_of::<f32>();
  let mut bytes = OwnedBuf::new(env, size_of_val(cpu_li))?;
  for (chunk, share) in bytes
    .as_mut_slice()
    .chunks_exact_mut(width)
    .zip(cpu_li.iter())
  {
    chunk.copy_from_slice(&share.to_ne_bytes());
  }
  Ok(bytes)
}

/// The shares of the cores as a buffer, with the share of the whole and the
/// loads.
fn cpu_of(env: &Env<'_>, round: &Sample) -> Result<CpuBuf, JsError> {
  Ok(CpuBuf {
    cpu_li: cpu_buf(env, &round.cpu_li)?,
    cpu: f64::from(round.cpu),
    load: load_of(round),
  })
}

/// Everything of one round, the shares of the cores as a buffer.
fn all_buf(env: &Env<'_>, round: &Sample) -> Result<AllBuf, JsError> {
  Ok(AllBuf {
    cpu_li: cpu_buf(env, &round.cpu_li)?,
    cpu: f64::from(round.cpu),
    load: load_of(round),
    memory: mem_of(round.memory),
    swap: mem_of(round.swap),
    disk_li: round.disk_li.iter().map(disk_of).collect(),
    net_li: net_li_of(round),
    temperature_li: temperature_li_of(round),
    fan_li: fan_li(),
    proc_count: proc_count_of(round),
  })
}

/// The rows a round keeps for the table, which the sampler caps.
fn proc_count_of(round: &Sample) -> u32 {
  // The sampler caps the table at `PROC_MAX`, which fits a `u32`.
  round.proc_li.len() as u32
}

/// One row of the table, as the page reads it.
fn proc_of(proc: &sampler::Proc) -> Proc {
  Proc {
    pid: proc.pid,
    name: proc.name.clone(),
    cpu: f64::from(proc.cpu),
    memory: proc.memory,
    status: proc.status.clone(),
    run_time: proc.run_time,
  }
}

/// What the table leaves out of a process, as the page reads it.
fn detail_of(detail: sampler::ProcDetail) -> ProcDetail {
  ProcDetail {
    pid: detail.pid,
    name: detail.name,
    status: detail.status,
    cmd: detail.cmd,
    exe: detail.exe,
    cwd: detail.cwd,
    parent_pid: detail.parent_pid,
    read_rate: detail.read_rate,
    write_rate: detail.write_rate,
    virtual_memory: detail.virtual_memory,
    start_time: detail.start_time,
    accumulated_cpu_time: detail.accumulated_cpu_time,
  }
}

/// The column a name names. An unknown name falls to the order the page falls
/// to, the memory.
fn sort_of(name: &str) -> ProcSort {
  match name {
    "cpu" => ProcSort::Cpu,
    "name" => ProcSort::Name,
    "pid" => ProcSort::Pid,
    _ => ProcSort::Memory,
  }
}

// The watches: a round pushed to the page off its thread, at an interval.

/// What a watch reads, by the name the page gives it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Kind {
  Info,
  Cpu,
  Memory,
  NetLi,
  TemperatureLi,
  FanLi,
  All,
}

impl Kind {
  /// The kind a name names, `None` for a name the plugin does not take.
  fn of(name: &str) -> Option<Self> {
    Some(match name {
      "info" => Self::Info,
      "cpu" => Self::Cpu,
      "memory" => Self::Memory,
      "net_li" => Self::NetLi,
      "temperature_li" => Self::TemperatureLi,
      "fan_li" => Self::FanLi,
      "all" => Self::All,
      _ => return None,
    })
  }
}

/// What a watch that cannot go on pushes to the page: the text of the error.
/// The watch stops after it, and its id names no watch.
#[derive(Debug, Clone, PartialEq, Eq, ToJs)]
pub struct WatchError {
  /// The message of the error the watch stopped on.
  pub error: String,
}

impl JsType for WatchError {
  const TAG: Tag = TAG_VALUE;
  const NAME: &'static str = "WatchError";
}

/// What one round of a watch pushes, by the kind of the watch. It crosses to
/// the page as the answer of the getter of the same name.
enum Push {
  Info(Info),
  Cpu(Cpu),
  Memory(Memory),
  NetLi(Vec<Net>),
  TemperatureLi(Vec<Temperature>),
  FanLi(Vec<Fan>),
  All(All),
}

impl JsType for Push {
  const TAG: Tag = TAG_VALUE;
  const NAME: &'static str = "value";
}

impl ToJs for Push {
  unsafe fn to_slot(&self, env: &Env<'_>) -> Result<Slot, JsError> {
    match self {
      Self::Info(info) => unsafe { info.to_slot(env) },
      Self::Cpu(cpu) => unsafe { cpu.to_slot(env) },
      Self::Memory(memory) => unsafe { memory.to_slot(env) },
      Self::NetLi(net_li) => unsafe { net_li.to_slot(env) },
      Self::TemperatureLi(temperature_li) => unsafe { temperature_li.to_slot(env) },
      Self::FanLi(fan_li) => unsafe { fan_li.to_slot(env) },
      Self::All(all) => unsafe { all.to_slot(env) },
    }
  }
}

impl Push {
  /// Sends the push through the channel of the page: the arguments cross on
  /// the thread of the function. `Ok(false)` when the page stopped the watch
  /// while the round was read, and the error of a channel that is gone.
  fn send(self, stop: &AtomicBool, channel: &JsChannel) -> Result<bool, JsError> {
    if stop.load(Ordering::Relaxed) {
      return Ok(false);
    }
    channel.emit((self,))?;
    Ok(true)
  }
}

/// One round of a watch: the host is read on the thread of the watch, the
/// round stays for the getters, and what the kind reads is built and pushed
/// after every lock is let go, so neither the thread of the page nor a reader
/// of the round waits on the read.
fn tick(stop: &AtomicBool, kind: Kind, channel: &JsChannel) -> Result<bool, JsError> {
  let round = sample_round()?;
  let push = match kind {
    // The header comes from the sampler, read once: the round of the read
    // above is kept for the getters and nothing more is read for this kind.
    Kind::Info => Push::Info(with_sampler(|sampler| info_of(sampler.info()))?),
    Kind::Cpu => Push::Cpu(Cpu {
      cpu_li: shares_li(&round),
      cpu: f64::from(round.cpu),
      load: load_of(&round),
    }),
    Kind::Memory => Push::Memory(memory_of(&round)),
    Kind::NetLi => Push::NetLi(net_li_of(&round)),
    Kind::TemperatureLi => Push::TemperatureLi(temperature_li_of(&round)),
    Kind::FanLi => Push::FanLi(fan_li()),
    Kind::All => Push::All(All {
      cpu_li: shares_li(&round),
      cpu: f64::from(round.cpu),
      load: load_of(&round),
      memory: mem_of(round.memory),
      swap: mem_of(round.swap),
      disk_li: round.disk_li.iter().map(disk_of).collect(),
      net_li: net_li_of(&round),
      temperature_li: temperature_li_of(&round),
      fan_li: fan_li(),
      proc_count: proc_count_of(&round),
    }),
  };
  push.send(stop, channel)
}

/// The longest the thread of a watch sleeps in one go: `unwatch` is heard
/// within this, whatever the period of the watch.
const WATCH_SLEEP_MAX: Duration = Duration::from_millis(250);

/// The longest period a watch takes: a day, which an instant holds on every
/// platform. A page that asks for more is out of range.
const WATCH_PERIOD_MAX: Duration = Duration::from_secs(24 * 60 * 60);

/// Sleeps until `deadline` in slices the stop of the watch is read between.
/// Answers whether the watch goes on.
fn sleep_until(stop: &AtomicBool, deadline: Instant) -> bool {
  loop {
    if stop.load(Ordering::Relaxed) {
      return false;
    }
    let now = Instant::now();
    if now >= deadline {
      return true;
    }
    thread::sleep((deadline - now).min(WATCH_SLEEP_MAX));
  }
}

/// The time a watch holds its channel after it posts a last push: the sequence
/// of the page runs a push posted to a channel that is still there, and drops
/// the one it has not run when the channel goes.
const WATCH_REPORT_GRACE: Duration = Duration::from_millis(250);

/// Ends a watch that cannot go on: its entry leaves the table, so the page does
/// not hold an id that pushes nothing, and the page hears of it where its
/// channel still takes a push. The channel outlives the report by
/// [`WATCH_REPORT_GRACE`]: the push is dropped with the channel otherwise.
fn watch_fail(id: u64, channel: &JsChannel, error: JsError) {
  watch_li().remove(&id);
  let reported = channel
    .emit((WatchError {
      error: error.message().to_owned(),
    },))
    .is_ok();
  if reported {
    thread::sleep(WATCH_REPORT_GRACE);
  }
}

/// The thread of a watch: it reads the host at the interval and pushes what
/// the kind reads through the channel, which carries it to the thread of the
/// page. It stops when the page lets the watch go, and when the channel of the
/// page is gone; its channel, and the entry of its id, go with it.
///
/// The contract of the stop: the flag is read before a push is posted, and the
/// sleep between two rounds is cut in slices of at most [`WATCH_SLEEP_MAX`], so
/// the thread hears `unwatch` within that slice. No round is posted after it:
/// the one push that had already passed its check when the stop came is posted
/// once, and the page may see it after `unwatch` returned.
fn watch_run(id: u64, stop: Arc<AtomicBool>, kind: Kind, period: Duration, channel: JsChannel) {
  let mut deadline = Instant::now() + period;
  loop {
    if !sleep_until(&stop, deadline) {
      return;
    }
    // The next round is one period after this one, and never before now: a
    // slow read does not bunch the reads up.
    deadline += period;
    let now = Instant::now();
    if deadline < now {
      deadline = now + period;
    }
    match tick(&stop, kind, &channel) {
      // Pushed: the watch goes on.
      Ok(true) => {}
      // The page stopped the watch, and took its entry with the stop.
      Ok(false) => return,
      // The watch cannot go on: it reports the error and lets its entry go.
      Err(error) => return watch_fail(id, &channel, error),
    }
  }
}

/// A watch the page holds: the flag its thread reads to stop.
struct Watch {
  stop: Arc<AtomicBool>,
}

/// The watches of the page, by id.
static WATCH_LI: Mutex<BTreeMap<u64, Watch>> = Mutex::new(BTreeMap::new());

/// The id of the next watch. Zero names no watch.
static WATCH_ID: AtomicU64 = AtomicU64::new(1);

/// The watches, locked.
fn watch_li() -> MutexGuard<'static, BTreeMap<u64, Watch>> {
  WATCH_LI.lock()
}

/// Keeps the callback of the page as a channel and starts the thread of the
/// watch. The id it answers stops the watch with `unwatch`.
///
/// `ms` runs from [`sampler::MIN_PERIOD`] to [`WATCH_PERIOD_MAX`]: a watch
/// faster than the read of the cpu of `sysinfo` would push the numbers of the
/// read before, and answer a period the host cannot hold.
fn watch_start(
  env: &Env<'_>,
  kind: String,
  ms: u64,
  callback: JsFunction<'_>,
) -> Result<u64, JsError> {
  let Some(kind) = Kind::of(&kind) else {
    return Err(JsError::type_error(format!(
      "wants info, cpu, memory, net_li, temperature_li, fan_li or all, got {kind}"
    )));
  };
  let period = Duration::from_millis(ms);
  if !(sampler::MIN_PERIOD..=WATCH_PERIOD_MAX).contains(&period) {
    return Err(JsError::range_error(format!(
      "ms wants a count of milliseconds from {} to {}, got {ms}",
      sampler::MIN_PERIOD.as_millis(),
      WATCH_PERIOD_MAX.as_millis()
    )));
  }
  let channel = env.channel(&callback)?;
  let stop = Arc::new(AtomicBool::new(false));
  let id = WATCH_ID.fetch_add(1, Ordering::Relaxed);
  // The entry goes before the thread, so that a thread that fails at once
  // finds it and lets it go.
  watch_li().insert(
    id,
    Watch {
      stop: Arc::clone(&stop),
    },
  );
  let worker = stop;
  let spawned = thread::Builder::new()
    .name("sysinfo watch".into())
    .spawn(move || watch_run(id, worker, kind, period, channel));
  if let Err(error) = spawned {
    watch_li().remove(&id);
    return Err(JsError::from(error));
  }
  Ok(id)
}

/// The module the page imports as `web0:sysinfo`. Every getter answers a piece
/// of one round of the sampler; the first getter reads the host, and a watch
/// keeps reading it and pushes the same shapes off the thread of the page.
#[plugin(name = "sysinfo")]
pub mod api {
  use std::sync::atomic::Ordering;

  use web0_plugin::{Env, JsError, JsFunction, export};

  use super::{
    AllBuf, CpuBuf, Fan, Info, Memory, Net, Proc, ProcDetail, Temperature, UNAVAILABLE_LI, all_buf,
    cpu_of, detail_of, info_of, memory_of, net_li_of, proc_li, proc_of, round_of, sample_round,
    sort_of, temperature_li_of, watch_li, watch_start, with_round, with_sampler,
  };

  /// The system, the kernel, the host and the cpu, read once.
  #[export]
  pub fn info() -> Result<Info, JsError> {
    with_sampler(|sampler| info_of(sampler.info()))
  }

  /// The shares of the cores, as the bytes of a `Float32Array`, with the share
  /// of the whole and the loads.
  #[export]
  pub fn cpu(env: &Env<'_>) -> Result<CpuBuf, JsError> {
    with_round(|round| cpu_of(env, round))
  }

  /// The memory, the swap and the disks of the last round.
  #[export]
  pub fn memory() -> Result<Memory, JsError> {
    with_round(|round| Ok(memory_of(round)))
  }

  /// Every interface of the network, its rates in bytes a second.
  #[export]
  pub fn net_li() -> Result<Vec<Net>, JsError> {
    with_round(|round| Ok(net_li_of(round)))
  }

  /// Every sensor of temperature the platform reads; on a phone it reads none.
  #[export]
  pub fn temperature_li() -> Result<Vec<Temperature>, JsError> {
    with_round(|round| Ok(temperature_li_of(round)))
  }

  /// The fans, which `sysinfo` reads on no platform: the page shows the place
  /// as empty.
  #[export]
  pub fn fan_li() -> Vec<Fan> {
    super::fan_li()
  }

  /// The lists this platform does not give: they answer empty all the same,
  /// and the page marks their place.
  #[export]
  pub fn unavailable_li() -> Vec<&'static str> {
    UNAVAILABLE_LI.to_vec()
  }

  /// Everything of one round, read again: the shares of the cores as the bytes
  /// of a `Float32Array`, the loads, the memory, the swap, the disks, the
  /// network, the temperatures, the fans and the rows of the table.
  #[export]
  pub fn all(env: &Env<'_>) -> Result<AllBuf, JsError> {
    let round = sample_round()?;
    all_buf(env, &round)
  }

  /// The table of the last round, in the order of `sort` (`cpu`, `memory`,
  /// `name` or `pid`; an unknown column falls to the memory), the rows whose
  /// name or pid carries `filter`, without regard to the case.
  #[export]
  pub fn process_li(sort: String, filter: Option<String>) -> Result<Vec<Proc>, JsError> {
    with_round(|round| {
      Ok(
        proc_li(
          &round.proc_li,
          sort_of(&sort),
          filter.as_deref().unwrap_or(""),
        )
        .into_iter()
        .map(proc_of)
        .collect(),
      )
    })
  }

  /// What the table leaves out of the process `pid`, or nothing when it is
  /// gone.
  #[export]
  pub fn process_detail(pid: u32) -> Result<Option<ProcDetail>, JsError> {
    round_of()?;
    with_sampler(|sampler| sampler.process_detail(pid).map(detail_of))
  }

  /// Pushes what the getter `kind` reads (`info`, `cpu`, `memory`, `net_li`,
  /// `temperature_li`, `fan_li` or `all`) to `callback` every `ms`
  /// milliseconds, off the thread of the page, and answers the id of the
  /// watch, which `unwatch` stops. The shares of the cores cross as numbers
  /// here: the bytes of a buffer stay on the thread of the page.
  ///
  /// `ms` runs from `sampler::MIN_PERIOD` to a day. A watch that cannot go on
  /// pushes `{ error }` and stops, and its id names no watch after that.
  #[export]
  pub fn watch(
    env: &Env<'_>,
    kind: String,
    ms: u64,
    callback: JsFunction<'_>,
  ) -> Result<u64, JsError> {
    watch_start(env, kind, ms, callback)
  }

  /// Stops the watch `id`, and answers whether a watch was stopped. The thread
  /// of the watch hears it within `WATCH_SLEEP_MAX` and lets its channel go; a
  /// push that was already on its way when the stop came may run on the page
  /// once after this returns, and no round after it is posted.
  #[export]
  pub fn unwatch(id: u64) -> bool {
    let Some(watch) = watch_li().remove(&id) else {
      return false;
    };
    watch.stop.store(true, Ordering::Relaxed);
    true
  }
}
