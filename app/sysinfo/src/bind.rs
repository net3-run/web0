//! What the page imports as `web0:sysinfo`: the readings of [`crate::sampler`]
//! turned into the values and buffers of the plugin SDK. The arithmetic stays
//! in the sampler; this file carries it across the boundary, and the one
//! scheduler that pushes the rounds of the watches to the page off its thread.

use std::{
  cmp::Reverse,
  collections::BinaryHeap,
  future::Future,
  mem::{size_of, size_of_val},
  pin::Pin,
  sync::{
    Arc, OnceLock,
    atomic::{AtomicU64, Ordering},
  },
  task::{Context, Poll, Wake, Waker},
  thread,
  time::{Duration, Instant},
};

use ihash::{HashMap, HashMapExt};
use parking_lot::{Condvar, Mutex, MutexGuard};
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

/// The round the getters answer from, and the moment it stands until. Only a
/// read of the getters — and the sampler's first round — anchor the span
/// anew: the rounds the watches push replace the round and stand for the span
/// it stood for, for a watch that ticks faster than the period would keep the
/// getters from reading again. Past the moment, some shard of the round is
/// due, and the next getter reads again rather than hand out a shard older
/// than a period.
static ROUND: Mutex<Option<(Arc<Sample>, Instant)>> = Mutex::new(None);

/// The header of the host: it was read once, with the sampler it stands with,
/// and nothing of it changes while the client runs.
static INFO: OnceLock<Info> = OnceLock::new();

/// The sampler, locked.
fn lock_sampler() -> MutexGuard<'static, Option<Sampler>> {
  SAMPLER.lock()
}

/// The round, locked.
fn lock_round() -> MutexGuard<'static, Option<(Arc<Sample>, Instant)>> {
  ROUND.lock()
}

/// The sampler, made on the first read of the host.
fn sampler_of(slot: &mut Option<Sampler>) -> Result<&mut Sampler, JsError> {
  match slot {
    Some(sampler) => Ok(sampler),
    None => {
      let sampler = Sampler::new().map_err(|error| JsError::error(error.to_string()))?;
      Ok(slot.insert(sampler))
    }
  }
}

/// The header of the host: the one read with the sampler, and no read of the
/// host again. The first read of the header makes the sampler with it; the
/// reads after answer the copy of it, and lock the sampler for nothing.
fn info_of_host() -> Result<Info, JsError> {
  if let Some(info) = INFO.get() {
    return Ok(info.clone());
  }
  let mut slot = lock_sampler();
  let info = info_of(sampler_of(&mut slot)?.info());
  // A read that raced in set the same readings; the first stands.
  let _ = INFO.set(info.clone());
  Ok(info)
}

/// The round of the getters: the standing round for one period from the
/// moment a getter handed it out, read again when the span is out. Answering
/// a standing round takes no lock of the sampler, so a getter never waits on
/// the read of a watch; the read of an out-of-span round does, and the shapes
/// the callers build come after the sampler is let go.
fn round_of() -> Result<Arc<Sample>, JsError> {
  if let Some((round, until)) = lock_round().as_ref()
    && *until > Instant::now()
  {
    return Ok(Arc::clone(round));
  }
  let mut slot = lock_sampler();
  // A read that ran while this one waited for the sampler keeps its round.
  if let Some((round, until)) = lock_round().as_ref()
    && *until > Instant::now()
  {
    return Ok(Arc::clone(round));
  }
  let sampler = sampler_of(&mut slot)?;
  let round = sampler.sample();
  // The span anchors at the delivery, for the read of a round may run longer
  // than the period itself: a round that stood from its shards' own stamps
  // would be out of span the moment it was handed out, and the getters would
  // read the host on every call. The read is the getter's own, so the getter
  // reads at most once a period, whatever the watches do.
  let until = Instant::now() + sampler.period;
  drop(slot);
  *lock_round() = Some((Arc::clone(&round), until));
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

/// Everything of one round but the shares of the cores, which the push of a
/// watch crosses as numbers and the getter of the buffer as bytes: the rest
/// of the two whole-round shapes is one build, and each takes it from here.
struct AllBase {
  /// The share of the whole machine, 0 to 1.
  cpu: f64,
  /// The load averages of the last 1, 5 and 15 minutes; zeros where the
  /// system has none.
  load: (f64, f64, f64),
  /// The memory of the host.
  memory: Mem,
  /// The swap of the host.
  swap: Mem,
  /// Every disk the host mounts.
  disk_li: Vec<Disk>,
  /// Every interface of the network.
  net_li: Vec<Net>,
  /// Every sensor of temperature the platform reads.
  temperature_li: Vec<Temperature>,
  /// Every fan, which `sysinfo` reads on no platform.
  fan_li: Vec<Fan>,
  /// The rows the round keeps for the table.
  proc_count: u32,
}

impl AllBase {
  /// The push of a watch, with the shares of the cores as numbers.
  fn all(self, cpu_li: Vec<f64>) -> All {
    All {
      cpu_li,
      cpu: self.cpu,
      load: self.load,
      memory: self.memory,
      swap: self.swap,
      disk_li: self.disk_li,
      net_li: self.net_li,
      temperature_li: self.temperature_li,
      fan_li: self.fan_li,
      proc_count: self.proc_count,
    }
  }

  /// The answer of the getter, with the shares of the cores as the bytes the
  /// host holds.
  fn buf(self, env: &Env<'_>, cpu_li: &[f32]) -> Result<AllBuf, JsError> {
    Ok(AllBuf {
      cpu_li: cpu_buf(env, cpu_li)?,
      cpu: self.cpu,
      load: self.load,
      memory: self.memory,
      swap: self.swap,
      disk_li: self.disk_li,
      net_li: self.net_li,
      temperature_li: self.temperature_li,
      fan_li: self.fan_li,
      proc_count: self.proc_count,
    })
  }
}

/// The base of the whole-round shapes, from a round.
fn all_base(round: &Sample) -> AllBase {
  AllBase {
    cpu: f64::from(round.cpu),
    load: load_of(round),
    memory: mem_of(round.memory),
    swap: mem_of(round.swap),
    disk_li: round.disk_li.iter().map(disk_of).collect(),
    net_li: net_li_of(round),
    temperature_li: temperature_li_of(round),
    fan_li: fan_li(),
    proc_count: proc_count_of(round),
  }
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

  /// What a round of the kind refreshes, as the bits of the demand of the
  /// sampler: a watch pays for the shards of what it pushes, and the header
  /// and the fans come from what the sampler holds already.
  fn need(self) -> u32 {
    match self {
      Self::Info | Self::FanLi => 0,
      Self::Cpu => sampler::NEED_CPU,
      // The memory of a watch pushes the disks of the round with it.
      Self::Memory => sampler::NEED_MEMORY | sampler::NEED_DISK,
      Self::NetLi => sampler::NEED_NET,
      Self::TemperatureLi => sampler::NEED_TEMPERATURE,
      Self::All => sampler::NEED_ALL,
    }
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

/// What one round of a watch pushes, by the kind of the watch.
fn push_of(kind: Kind, round: &Sample) -> Result<Push, JsError> {
  Ok(match kind {
    // The header comes from the static it was read into once, and nothing
    // more is read for this kind.
    Kind::Info => Push::Info(info_of_host()?),
    Kind::Cpu => Push::Cpu(Cpu {
      cpu_li: shares_li(round),
      cpu: f64::from(round.cpu),
      load: load_of(round),
    }),
    Kind::Memory => Push::Memory(memory_of(round)),
    Kind::NetLi => Push::NetLi(net_li_of(round)),
    Kind::TemperatureLi => Push::TemperatureLi(temperature_li_of(round)),
    Kind::FanLi => Push::FanLi(fan_li()),
    Kind::All => Push::All(all_base(round).all(shares_li(round))),
  })
}

/// The round of one tick: the shards of `need` read when their own spans are
/// out, and the round the sampler stands on when none is — nothing is read
/// for a demand of no shard, or for shards inside their spans. A watch keeps
/// its period, and the readings are as fresh as the sampler lets them be.
/// The round the watches push replaces what the getters answer and stands for
/// the span it stood for: the span anchors anew where the getters read, and
/// nowhere here but the sampler's first round, for a watch that ticks faster
/// than the period would keep the getters from reading again.
fn tick_round(need: u32) -> Result<Arc<Sample>, JsError> {
  let mut slot = lock_sampler();
  let sampler = sampler_of(&mut slot)?;
  let Some(round) = sampler.sample_ready(need) else {
    // No shard of the demand is due: what the sampler stands on answers,
    // with nothing read and the span of the getters standing as it stood.
    return Ok(sampler.standing());
  };
  let until = match lock_round().as_ref() {
    Some((_, stood)) => *stood,
    // The first round of the sampler read every shard, and stands for a full
    // span of its own.
    None => Instant::now() + sampler.period,
  };
  drop(slot);
  *lock_round() = Some((Arc::clone(&round), until));
  Ok(round)
}

/// The longest period a watch takes: a day, which an instant holds on every
/// platform. A page that asks for more is out of range.
const WATCH_PERIOD_MAX: Duration = Duration::from_secs(24 * 60 * 60);

/// A watch the page holds: what it pushes, how often, and where to.
struct Watch {
  kind: Kind,
  period: Duration,
  channel: JsChannel,
}

/// The one push of a watch that failed: the call of the error, which holds the
/// channel until the page ran it. The scheduler polls it, and lets the channel
/// go then.
struct Report {
  call: Pin<Box<dyn Future<Output = ()> + Send>>,
}

impl Report {
  /// Keeps `channel` until the page ran `error`, wherever the call ends.
  fn new(channel: &JsChannel, error: String) -> Self {
    let call = channel.call_async::<_, ()>((WatchError { error },));
    Self {
      call: Box::pin(async move {
        // The call ran, or the channel is gone: either way the report is over.
        let _ = call.await;
      }),
    }
  }

  /// Runs the call one step, and answers whether it is over.
  fn poll(&mut self, context: &mut Context<'_>) -> Poll<()> {
    self.call.as_mut().poll(context)
  }
}

/// The scheduler of the watches: every watch, the round it pushes next, the
/// reports of the watches that failed, and the one thread that runs them.
struct Sched {
  /// The watches of the page, by id.
  watch_li: HashMap<u64, Watch>,
  /// The next round of every watch, the earliest first. An entry of a watch let
  /// go stays until it is popped, and is skipped then.
  due_li: BinaryHeap<Reverse<(Instant, u64)>>,
  /// The reports of the watches that failed, until their calls ran.
  report_li: Vec<Report>,
  /// The thread is up.
  started: bool,
  /// A report woke the thread: its next poll is due before any wait.
  woken: bool,
}

static SCHED: OnceLock<Mutex<Sched>> = OnceLock::new();

/// The scheduler, behind its one lock.
fn sched() -> MutexGuard<'static, Sched> {
  SCHED
    .get_or_init(|| {
      Mutex::new(Sched {
        watch_li: HashMap::new(),
        due_li: BinaryHeap::new(),
        report_li: Vec::new(),
        started: false,
        woken: false,
      })
    })
    .lock()
}

static SCHED_CV: Condvar = Condvar::new();

/// The time of the scheduler, in milliseconds: zero counts the real clock,
/// and any other count is the one a test drives, so the rounds follow the
/// time the test gives them and not the load of the machine.
static SCHED_MS: AtomicU64 = AtomicU64::new(0);

/// Where the driven time starts: an instant of the real clock, taken when a
/// test first drives the time, so the rounds of the heap line up with the
/// driven milliseconds against one line.
static SCHED_EPOCH: OnceLock<Instant> = OnceLock::new();

/// Whether the time is the one a test drives.
fn sched_virtual() -> bool {
  SCHED_MS.load(Ordering::Relaxed) != 0
}

/// The time the scheduler counts: the real clock where the client runs, and
/// the epoch plus the driven milliseconds where a test drives them.
fn sched_now() -> Instant {
  let ms = SCHED_MS.load(Ordering::Relaxed);
  if ms == 0 {
    return Instant::now();
  }
  SCHED_EPOCH
    .get_or_init(Instant::now)
    .checked_add(Duration::from_millis(ms))
    .expect("a virtual time a test drove to")
}

/// Puts the scheduler on the time the tests drive. The tests of the watches
/// run this: the client counts the real clock, as it always did.
pub fn sched_clock_virtual() {
  // Zero names the real time, so the driven time starts off it.
  SCHED_MS.store(1, Ordering::Relaxed);
}

/// Moves the driven time `ms` forward, and wakes the scheduler: the rounds due
/// in the time moved to push where the test drives the host of the page.
pub fn sched_clock_advance(ms: u64) {
  {
    // The move lands under the lock of the scheduler, so the look the thread
    // takes at the time never straddles it.
    let _sched = sched();
    SCHED_MS.fetch_add(ms, Ordering::Relaxed);
  }
  SCHED_CV.notify_one();
}

/// The id of the next watch. Zero names no watch.
static WATCH_ID: AtomicU64 = AtomicU64::new(1);

/// The waker of a report: the run of the call wakes the scheduler, which polls
/// the report and lets its channel go.
struct ReportWake;

impl Wake for ReportWake {
  fn wake(self: Arc<Self>) {
    Self::wake_by_ref(&self);
  }

  fn wake_by_ref(self: &Arc<Self>) {
    sched().woken = true;
    SCHED_CV.notify_one();
  }
}

/// Ends a watch that cannot go on: its entry leaves the table, so the page does
/// not hold an id that pushes nothing, and the page hears of it where its
/// channel still takes a push. The channel outlives the call: the scheduler
/// lets it go once the page ran the error.
fn watch_fail(id: u64, channel: &JsChannel, error: JsError) {
  let mut sched = sched();
  sched.watch_li.remove(&id);
  sched
    .report_li
    .push(Report::new(channel, error.message().to_owned()));
  drop(sched);
  SCHED_CV.notify_one();
}

/// Pushes one round to every watch of `job_li`, with at most one read of the
/// host for the lot, of the shards the kinds of the batch demand between them:
/// a watch of the cpu alone pays for the cpu alone, and the round read for one
/// watch is the round the next pushes.
fn push_round(job_li: Vec<(u64, Instant, Kind, Duration, JsChannel)>) {
  let need = job_li
    .iter()
    .fold(0, |need, (_, _, kind, ..)| need | kind.need());
  let round = match tick_round(need) {
    Ok(round) => round,
    Err(error) => {
      for (id, .., channel) in job_li {
        watch_fail(id, &channel, error.clone());
      }
      return;
    }
  };
  let mut push_li = Vec::with_capacity(job_li.len());
  for (id, due, kind, period, channel) in job_li {
    match push_of(kind, &round) {
      Ok(push) => push_li.push((id, due, period, channel, push)),
      Err(error) => watch_fail(id, &channel, error),
    }
  }
  // The next round is one period after the round pushed, counted from the end
  // of the read: a slow read does not bunch the rounds up.
  let now = sched_now();
  // The send holds the table: a watch let go while the round was read takes no
  // push, and the page sees no round after its `unwatch` returned. A push that
  // was on its way before the stop may still reach the page.
  let mut fail_li = Vec::new();
  {
    let mut sched = sched();
    for (id, due, period, channel, push) in push_li {
      if !sched.watch_li.contains_key(&id) {
        continue;
      }
      if let Err(error) = channel.emit((push,)) {
        fail_li.push((id, channel, error));
        continue;
      }
      let next = if due + period > now {
        due + period
      } else {
        now + period
      };
      sched.due_li.push(Reverse((next, id)));
    }
  }
  for (id, channel, error) in fail_li {
    watch_fail(id, &channel, error);
  }
}

/// The thread of the watches: it waits on the earliest round, pushes every
/// watch due then, and polls the reports of the failed ones. A watch and an
/// `unwatch` wake it to move the earliest round, and a report wakes it where
/// its call ran.
fn sched_run() {
  let waker = Waker::from(Arc::new(ReportWake));
  let mut context = Context::from_waker(&waker);
  let mut report_li = Vec::new();
  loop {
    // The reports whose calls ran let their channels go here.
    {
      let mut sched = sched();
      report_li.append(&mut sched.report_li);
    }
    report_li.retain_mut(|report| report.poll(&mut context).is_pending());

    let mut job_li = Vec::new();
    {
      let mut sched = sched();
      // A report woke the thread: poll it again before it waits.
      if sched.woken {
        sched.woken = false;
        continue;
      }
      // The time the thread counts by stands under the lock, so a move of the
      // driven time lands whole before it or after it, never in between.
      let now = sched_now();
      while let Some(Reverse((due, id))) = sched.due_li.peek().copied() {
        if due > now {
          break;
        }
        sched.due_li.pop();
        // An entry of a watch let go names it no longer.
        let Some(watch) = sched.watch_li.get(&id) else {
          continue;
        };
        job_li.push((id, due, watch.kind, watch.period, watch.channel.clone()));
      }
      if job_li.is_empty() {
        // The driven time moves only where a test moves it: the thread waits
        // for the move instead of the wall.
        if sched_virtual() {
          SCHED_CV.wait(&mut sched);
        } else {
          match sched.due_li.peek() {
            Some(&Reverse((due, _))) => {
              SCHED_CV.wait_until(&mut sched, due);
            }
            None => {
              SCHED_CV.wait(&mut sched);
            }
          }
        }
        continue;
      }
    }
    push_round(job_li);
  }
}

/// Stops the watch `id`, and answers whether a watch was stopped. Its channel
/// is let go here, and no round is posted after this returns.
fn watch_stop(id: u64) -> bool {
  let removed = sched().watch_li.remove(&id);
  let stopped = removed.is_some();
  drop(removed);
  if stopped {
    SCHED_CV.notify_one();
  }
  stopped
}

/// Keeps the callback of the page as a channel and starts the one scheduler.
/// The id it answers stops the watch with `unwatch`.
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
  let id = WATCH_ID.fetch_add(1, Ordering::Relaxed);
  let due = sched_now() + period;
  let mut sched = sched();
  if !sched.started {
    thread::Builder::new()
      .name("sysinfo watch".into())
      .spawn(sched_run)?;
    sched.started = true;
  }
  sched.watch_li.insert(
    id,
    Watch {
      kind,
      period,
      channel,
    },
  );
  sched.due_li.push(Reverse((due, id)));
  drop(sched);
  SCHED_CV.notify_one();
  Ok(id)
}

/// The module the page imports as `web0:sysinfo`. Every getter answers a piece
/// of one round of the sampler; the first getter reads the host, and a watch
/// keeps reading it and pushes the same shapes off the thread of the page.
#[plugin(name = "sysinfo")]
pub mod api {
  use web0_plugin::{Env, JsError, JsFunction, export};

  use super::{
    AllBuf, CpuBuf, Fan, Info, Memory, Net, Proc, ProcDetail, Temperature, UNAVAILABLE_LI,
    all_base, cpu_of, detail_of, info_of_host, memory_of, net_li_of, proc_li, proc_of, round_of,
    sort_of, temperature_li_of, watch_start, watch_stop, with_round, with_sampler,
  };

  /// The system, the kernel, the host and the cpu, read once.
  #[export]
  pub fn info() -> Result<Info, JsError> {
    info_of_host()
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

  /// Everything of one round: the shares of the cores as the bytes of a
  /// `Float32Array`, the loads, the memory, the swap, the disks, the network,
  /// the temperatures, the fans and the rows of the table.
  #[export]
  pub fn all(env: &Env<'_>) -> Result<AllBuf, JsError> {
    let round = round_of()?;
    all_base(&round).buf(env, &round.cpu_li)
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

  /// Stops the watch `id`, and answers whether a watch was stopped. Its channel
  /// is let go here, and no round is posted after this returns; a round that
  /// was already on its way may still reach the page once.
  #[export]
  pub fn unwatch(id: u64) -> bool {
    watch_stop(id)
  }
}
