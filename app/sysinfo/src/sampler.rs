//! What the host measures, turned into what the page reads. `sysinfo` does the
//! reading and keeps what a difference needs from the read before; the
//! arithmetic on its readings, the rates, the memory and the order of the
//! process table, stands apart in plain functions, so it is tested on numbers
//! and not on the machine that runs the test.

use std::{
  cmp::{Ordering, Reverse},
  path::Path,
  sync::Arc,
  time::{Duration, Instant},
};

#[cfg(not(any(target_os = "android", target_os = "ios")))]
use sysinfo::Components;
use sysinfo::{Disks, MINIMUM_CPU_UPDATE_INTERVAL, Networks, Pid, ProcessesToUpdate, System};

use crate::error::Result;

/// The system as the page names it in its header. Read once.
#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct Info {
  pub name: String,
  pub kernel: String,
  pub os_version: String,
  pub host_name: String,
  pub arch: String,
  /// Seconds since the epoch.
  pub boot_time: u64,
  pub cpu: String,
  pub core_count: usize,
}

/// Bytes.
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub struct Memory {
  pub total: u64,
  pub used: u64,
  pub available: u64,
}

#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct Disk {
  pub name: String,
  pub mount: String,
  pub kind: String,
  /// Bytes.
  pub total: u64,
  pub available: u64,
  /// Bytes a second, between the last two reads. Zero where the platform
  /// counts none.
  pub read_rate: u64,
  pub write_rate: u64,
}

#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct Net {
  pub name: String,
  /// Bytes a second, between the last two reads.
  pub recv_rate: u64,
  pub send_rate: u64,
}

#[derive(Debug, Default, Clone, PartialEq)]
pub struct Temperature {
  pub label: String,
  pub temperature: Option<f32>,
  pub max: Option<f32>,
}

#[derive(Debug, Default, Clone, PartialEq)]
pub struct Proc {
  pub pid: u32,
  pub name: String,
  /// A share of the whole machine, 0 to 1.
  pub cpu: f32,
  /// Bytes.
  pub memory: u64,
  pub status: String,
  /// Seconds.
  pub run_time: u64,
}

/// What the table leaves out, of one process. A path is empty where the
/// platform does not show it.
#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct ProcDetail {
  pub pid: u32,
  pub name: String,
  pub status: String,
  /// The command line, its parts joined by a space.
  pub cmd: String,
  pub exe: String,
  pub cwd: String,
  pub parent_pid: Option<u32>,
  /// Bytes a second, between the last two reads.
  pub read_rate: u64,
  pub write_rate: u64,
  /// Bytes.
  pub virtual_memory: u64,
  /// Seconds since the epoch.
  pub start_time: u64,
  /// Seconds of every core together.
  pub accumulated_cpu_time: u64,
}

/// The lists a platform leaves out, by the name the page knows them by. The
/// lists are there all the same and come back empty.
pub const UNAVAILABLE_LI: &[&str] = if cfg!(target_os = "ios") {
  // A phone app sees its own processes only, and reads no sensor.
  &["process_li", "temperature_li", "fan_li"]
} else if cfg!(target_os = "android") {
  &["temperature_li", "fan_li"]
} else {
  // `sysinfo` reads no fan.
  &["fan_li"]
};

/// One round of readings, handed out behind an [`Arc`]: a read inside a span
/// answers the round it was kept under, and the shards a round did not
/// refresh carry the [`Arc`]s of the round before, so no round is ever copied.
#[derive(Debug, Default, PartialEq)]
pub struct Sample {
  /// The usage of every core, 0 to 1.
  pub cpu_li: Arc<Vec<f32>>,
  /// The usage of the whole machine, 0 to 1.
  pub cpu: f32,
  /// The load averages of the last 1, 5 and 15 minutes. Zero where the system
  /// has none.
  pub load: [f32; 3],
  pub memory: Memory,
  pub swap: Memory,
  pub disk_li: Arc<Vec<Disk>>,
  pub net_li: Arc<Vec<Net>>,
  pub temperature_li: Arc<Vec<Temperature>>,
  /// Every process the page may show, the heaviest in memory first.
  pub proc_li: Arc<Vec<Proc>>,
}

/// The page never needs more rows than this in one round.
pub const PROC_MAX: usize = 400;

/// The shortest time between two reads of the host: `sysinfo` counts the usage
/// of a core over it, and answers the numbers of the read before to a read that
/// comes sooner.
pub const MIN_PERIOD: Duration = MINIMUM_CPU_UPDATE_INTERVAL;

/// The shards of a round, in the order of the demand bits: the usage and the
/// loads of the cores, the memory and the swap, the disks, the interfaces of
/// the network, the sensors of temperature, and the table of the processes.
const SHARD_CPU: usize = 0;
const SHARD_MEMORY: usize = 1;
const SHARD_DISK: usize = 2;
const SHARD_NET: usize = 3;
const SHARD_TEMPERATURE: usize = 4;
const SHARD_PROC: usize = 5;
/// How many shards a round carries.
const SHARD_N: usize = 6;

/// What a round demands, as the bits of the shards: a watch of one kind
/// demands the shards of what it pushes, and a round refreshes exactly the
/// demanded shards whose own span is out, carrying the rest from the round
/// before with nothing copied.
pub const NEED_CPU: u32 = 1 << SHARD_CPU;
pub const NEED_MEMORY: u32 = 1 << SHARD_MEMORY;
pub const NEED_DISK: u32 = 1 << SHARD_DISK;
pub const NEED_NET: u32 = 1 << SHARD_NET;
pub const NEED_TEMPERATURE: u32 = 1 << SHARD_TEMPERATURE;
pub const NEED_PROC: u32 = 1 << SHARD_PROC;
/// Every shard, as the getters demand.
pub const NEED_ALL: u32 =
  NEED_CPU | NEED_MEMORY | NEED_DISK | NEED_NET | NEED_TEMPERATURE | NEED_PROC;

/// Reads the host. Kept between the reads: CPU usage and the rates are
/// differences between two of them.
pub struct Sampler {
  system: System,
  disk_li: Disks,
  net_li: Networks,
  /// Read through IOKit and WMI, which an app on a phone is not given.
  #[cfg(not(any(target_os = "android", target_os = "ios")))]
  component_li: Components,
  info: Info,
  /// The last time each shard refreshed, in the order of the demand bits: a
  /// shard refreshes when its own span is out, and its rates count over the
  /// time since.
  at_li: [Option<Instant>; SHARD_N],
  /// The time the rates of the detail were taken over, which is the span
  /// since the last refresh of the table.
  elapsed: Duration,
  /// The shortest time between two refreshes of a shard, [`MIN_PERIOD`] at
  /// construction: a read that comes sooner answers the round of the read
  /// before. The page never moves it; the tests hold it far from the load of
  /// the machine, so what is inside the spans is no matter of the clock's
  /// exactness.
  pub period: Duration,
  /// The round of the read before, the one a read inside a span answers
  /// again. The shards a round did not refresh carry what this holds.
  last: Option<Arc<Sample>>,
  /// How often each shard refreshed, in the order of the demand bits: the
  /// seam the tests of the demand read, for a carried shard gives the values
  /// and the [`Arc`] of the round before, and only the count tells a refresh
  /// from a carry.
  pub refreshed_li: [u64; SHARD_N],
}

impl Sampler {
  /// Reads everything once, so that the first sample has a baseline.
  pub fn new() -> Result<Self> {
    let mut system = System::new()?;
    system.refresh_cpu_usage();
    system.refresh_memory();
    Ok(Self {
      info: Info::read(&system),
      system,
      disk_li: Disks::new_with_refreshed_list()?,
      net_li: Networks::new_with_refreshed_list()?,
      #[cfg(not(any(target_os = "android", target_os = "ios")))]
      component_li: Components::new_with_refreshed_list()?,
      at_li: [None; SHARD_N],
      elapsed: Duration::ZERO,
      period: MIN_PERIOD,
      last: None,
      refreshed_li: [0; SHARD_N],
    })
  }

  /// What does not change while the client runs.
  pub fn info(&self) -> &Info {
    &self.info
  }

  /// What the table leaves out of a process, as of the last read. `None`
  /// when the process is gone, or is not one the platform lets be seen.
  pub fn process_detail(&self, pid: u32) -> Option<ProcDetail> {
    let proc = self.system.process(Pid::from_u32(pid))?;
    let path = |path: Option<&Path>| {
      path.map_or_else(String::new, |path| path.to_string_lossy().into_owned())
    };
    let mut cmd = String::new();
    for part in proc.cmd() {
      if !cmd.is_empty() {
        cmd.push(' ');
      }
      cmd.push_str(&part.to_string_lossy());
    }
    let usage = proc.disk_usage();
    Some(ProcDetail {
      pid,
      name: proc.name().to_string_lossy().into_owned(),
      status: proc.status().to_string(),
      cmd,
      exe: path(proc.exe()),
      cwd: path(proc.cwd()),
      parent_pid: proc.parent().map(|pid| pid.as_u32()),
      read_rate: rate(usage.read_bytes, self.elapsed),
      write_rate: rate(usage.written_bytes, self.elapsed),
      virtual_memory: proc.virtual_memory(),
      start_time: proc.start_time(),
      accumulated_cpu_time: proc.accumulated_cpu_time(),
    })
  }

  /// Reads the shards the getters demand when their own spans are out, and
  /// answers the round of the read before when none is: the rates of a read
  /// inside a span would be counts over no time, so the round that stands is
  /// the truth there is. Nothing here waits and nothing is copied: a caller
  /// that slipped inside a span carries on at once with the round it already
  /// holds, behind the [`Arc`] it is kept under.
  ///
  /// The first read has nothing behind it: it reads every shard at once and
  /// answers the zero rates of a first read, which keeps a page that asks
  /// once out of a wait of a span.
  pub fn sample(&mut self) -> Arc<Sample> {
    // The getters demand every shard: the answer is as fresh as the spans of
    // the sampler let it be.
    self
      .read_due(NEED_ALL)
      .unwrap_or_else(|| Arc::clone(self.last.as_ref().expect("a round the spans stand on")))
  }

  /// Reads the shards of `need` whose own spans are out, and answers nothing
  /// when none is: the round of the read before still stands, and a watch
  /// that ticks inside a span pushes it rather than wait.
  pub fn sample_ready(&mut self, need: u32) -> Option<Arc<Sample>> {
    self.read_due(need)
  }

  /// Whether a round is due: the first one always is, and so is any shard of
  /// `need` whose own span is out.
  fn due_of(&self, need: u32) -> bool {
    self.last.is_none()
      || (0..SHARD_N).any(|shard| {
        need & (1 << shard) != 0 && self.at_li[shard].is_none_or(|at| at.elapsed() >= self.period)
      })
  }

  /// Reads the shards of `need` that are due, and carries the rest from the
  /// round before.
  fn read_due(&mut self, need: u32) -> Option<Arc<Sample>> {
    self.due_of(need).then(|| self.read(need))
  }

  /// The round of the read before, for a shard to carry: a round that reads
  /// some of the shards stands on the one that read them all.
  fn round_before(&self) -> &Sample {
    self
      .last
      .as_ref()
      .expect("a carried shard stands on the round before")
  }

  /// The round the sampler stands on: what the read before read, behind its
  /// [`Arc`]. A caller that answers it reads the host for nothing, for the
  /// shards of a demand that names none of them stand in it as they were.
  pub fn standing(&self) -> Arc<Sample> {
    Arc::clone(
      self
        .last
        .as_ref()
        .expect("a demand of no shard stands on the round before"),
    )
  }

  /// Whether the shard refreshes in this round: the demand names it, and its
  /// own span is out.
  fn due(&self, shard: usize, need: u32) -> bool {
    need & (1 << shard) != 0 && self.at_li[shard].is_none_or(|at| at.elapsed() >= self.period)
  }

  /// Stamps the shard with the moment its refresh stands at — the end of the
  /// refresh, so a slow read of one shard never stands a round behind its own
  /// delivery — and answers the span the rates of the shard count over: the
  /// time since the stamp of the refresh before, and no time at all for a
  /// first refresh, whose rates are zero.
  fn stamp(&mut self, shard: usize) -> Duration {
    let at = Instant::now();
    let span = self.at_li[shard].map_or(Duration::ZERO, |before| at.duration_since(before));
    self.at_li[shard] = Some(at);
    self.refreshed_li[shard] += 1;
    span
  }

  /// Reads the host, and nothing waits here: the caller says when. Each shard
  /// the demand names and the spans are out for refreshes, takes the stamp of
  /// its own refresh, and takes a new [`Arc`]; each shard left out keeps the
  /// [`Arc`] of the round before, with its rates standing. The round lands in
  /// the cache of the sampler and comes back as it is kept there.
  fn read(&mut self, mut need: u32) -> Arc<Sample> {
    // The first round carries nothing: with no round before, every shard
    // reads, whatever the demand asked for.
    if self.last.is_none() {
      need = NEED_ALL;
    }

    // The usage of the cores and the loads, which `sysinfo` counts over the
    // span since its own read before, held at the distance of the period at
    // the least.
    let (cpu_li, cpu, load);
    if self.due(SHARD_CPU, need) {
      self.system.refresh_cpu_usage();
      let average = System::load_average().unwrap_or_default();
      cpu_li = Arc::new(
        self
          .system
          .cpus()
          .iter()
          .map(|cpu| machine_share(cpu.usage(), 1))
          .collect(),
      );
      cpu = machine_share(self.system.global_cpu_usage(), 1);
      load = [
        average.one as f32,
        average.five as f32,
        average.fifteen as f32,
      ];
      self.stamp(SHARD_CPU);
    } else {
      let last = self.round_before();
      (cpu_li, cpu, load) = (Arc::clone(&last.cpu_li), last.cpu, last.load);
    }

    let (mem, swap);
    if self.due(SHARD_MEMORY, need) {
      self.system.refresh_memory();
      mem = memory(self.system.total_memory(), self.system.available_memory());
      swap = memory(self.system.total_swap(), self.system.free_swap());
      self.stamp(SHARD_MEMORY);
    } else {
      let last = self.round_before();
      (mem, swap) = (last.memory, last.swap);
    }

    let disk_li = if self.due(SHARD_DISK, need) {
      self.disk_li.refresh(true);
      let span = self.stamp(SHARD_DISK);
      Arc::new(
        self
          .disk_li
          .iter()
          .map(|disk| Disk {
            name: disk.name().to_string_lossy().into_owned(),
            mount: disk.mount_point().to_string_lossy().into_owned(),
            kind: format!("{:?}", disk.kind()),
            total: disk.total_space(),
            available: disk.available_space(),
            read_rate: rate(disk.usage().read_bytes, span),
            write_rate: rate(disk.usage().written_bytes, span),
          })
          .collect(),
      )
    } else {
      Arc::clone(&self.round_before().disk_li)
    };

    let net_li = if self.due(SHARD_NET, need) {
      self.net_li.refresh(false);
      let span = self.stamp(SHARD_NET);
      Arc::new(
        self
          .net_li
          .iter()
          .map(|(name, data)| Net {
            name: name.to_string_lossy().into_owned(),
            recv_rate: rate(data.received(), span),
            send_rate: rate(data.transmitted(), span),
          })
          .collect(),
      )
    } else {
      Arc::clone(&self.round_before().net_li)
    };

    let temperature_li = if self.due(SHARD_TEMPERATURE, need) {
      let li = self.temperature_li();
      self.stamp(SHARD_TEMPERATURE);
      Arc::new(li)
    } else {
      Arc::clone(&self.round_before().temperature_li)
    };

    let proc_li = if self.due(SHARD_PROC, need) {
      // The rates of the detail count over the span of the table, which the
      // stamp of the shard sets here.
      self.system.refresh_processes(ProcessesToUpdate::All, true);
      let span = self.stamp(SHARD_PROC);
      self.elapsed = span;
      let core_count = self.info.core_count;
      Arc::new(heaviest(
        self.system.processes().values(),
        PROC_MAX,
        |proc| proc.memory(),
        |proc| Proc {
          pid: proc.pid().as_u32(),
          name: proc.name().to_string_lossy().into_owned(),
          cpu: machine_share(proc.cpu_usage(), core_count),
          memory: proc.memory(),
          status: proc.status().to_string(),
          run_time: proc.run_time(),
        },
      ))
    } else {
      Arc::clone(&self.round_before().proc_li)
    };

    let sample = Arc::new(Sample {
      cpu_li,
      cpu,
      load,
      memory: mem,
      swap,
      disk_li,
      net_li,
      temperature_li,
      proc_li,
    });
    // The round a read inside a span answers again, kept as it is handed out.
    self.last = Some(Arc::clone(&sample));
    sample
  }

  #[cfg(not(any(target_os = "android", target_os = "ios")))]
  fn temperature_li(&mut self) -> Vec<Temperature> {
    self.component_li.refresh(false);
    self
      .component_li
      .iter()
      .map(|component| Temperature {
        label: component.label().to_owned(),
        temperature: component.temperature(),
        max: component.max(),
      })
      .collect()
  }

  #[cfg(any(target_os = "android", target_os = "ios"))]
  fn temperature_li(&mut self) -> Vec<Temperature> {
    Vec::new()
  }
}

impl Info {
  fn read(system: &System) -> Self {
    Self {
      name: System::name().unwrap_or_default(),
      kernel: System::kernel_version().unwrap_or_default(),
      os_version: System::os_version().unwrap_or_default(),
      host_name: System::host_name().unwrap_or_default(),
      arch: System::cpu_arch(),
      boot_time: System::boot_time().unwrap_or(0),
      cpu: system
        .cpus()
        .first()
        .map_or_else(String::new, |cpu| cpu.brand().to_owned()),
      core_count: system.cpus().len().max(1),
    }
  }
}

/// A count over a time, per second. Nothing when no time went by.
pub fn rate(count: u64, elapsed: Duration) -> u64 {
  if elapsed.is_zero() {
    return 0;
  }
  (count as f64 / elapsed.as_secs_f64()) as u64
}

/// Memory out of what the host counts: what is not available is used, so the
/// three agree whatever the host rounds.
pub fn memory(total: u64, available: u64) -> Memory {
  let available = available.min(total);
  Memory {
    total,
    used: total - available,
    available,
  }
}

/// A usage of `sysinfo`, in percent of one core, as a share of a machine of
/// `core_count` cores.
fn machine_share(usage: f32, core_count: usize) -> f32 {
  usage / 100.0 / core_count as f32
}

/// The heaviest `keep` rows of `all`, weighed by `weight`: the heavy ones
/// first, ties in the order of `all`, and only the kept rows run through
/// `build`. The whole table is scanned as weights alone, so the strings of a
/// row are built for the few hundred the page keeps and for no other.
pub fn heaviest<T>(
  all: impl IntoIterator<Item = T>,
  keep: usize,
  weight: impl Fn(&T) -> u64,
  mut build: impl FnMut(T) -> Proc,
) -> Vec<Proc> {
  // The heavy ones first, ties in the order they came in: one order for the
  // pick and the sort, so what is kept is what the whole table sorts to.
  let by_weight = |a: &(T, u64, usize), b: &(T, u64, usize)| b.1.cmp(&a.1).then(a.2.cmp(&b.2));
  // A weight, a place and the row itself: nothing of a row is built yet.
  let mut picked: Vec<(T, u64, usize)> = all
    .into_iter()
    .enumerate()
    .map(|(at, item)| {
      let weight = weight(&item);
      (item, weight, at)
    })
    .collect();
  let keep = keep.min(picked.len());
  if picked.len() > keep {
    // One linear pass lands the heaviest `keep` before the split, in no order
    // yet; the sort below gives them the order of the table.
    picked.select_nth_unstable_by(keep, by_weight);
  }
  picked[..keep].sort_unstable_by(by_weight);
  picked
    .into_iter()
    .take(keep)
    .map(|(item, ..)| build(item))
    .collect()
}

/// The column the process table is sorted by.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ProcSort {
  Cpu,
  Memory,
  Name,
  Pid,
}

/// Whether `hay` carries `needle`, already in lower case, without regard to
/// the case of `hay`. The names are short: no table of shifts is worth it.
fn ci_contains(hay: &str, needle: &str) -> bool {
  // Names are almost all ASCII, and there a byte answers a char: one scan of
  // slices, no decode of chars.
  if hay.is_ascii() && needle.is_ascii() {
    // `needle` is not empty: the filter of the table is trimmed, and an empty
    // one never reaches here.
    return hay
      .as_bytes()
      .windows(needle.len())
      .any(|part| part.eq_ignore_ascii_case(needle.as_bytes()));
  }
  hay.char_indices().any(|(at, _)| {
    let mut part = hay[at..].chars().flat_map(char::to_lowercase);
    needle.chars().all(|want| part.next() == Some(want))
  })
}

/// Whether `text`, already in lower case, is inside `pid` in decimal. The
/// digits land in a stack buffer: a table of four hundred rows matches its
/// pids without a `String` for any of them. `text` is not empty.
fn pid_carries(pid: u32, text: &str) -> bool {
  // A pid of `u32` is ten digits at most.
  let mut digit_li = [0; 10];
  let mut rest = pid;
  let mut at = digit_li.len();
  loop {
    at -= 1;
    digit_li[at] = b'0' + (rest % 10) as u8;
    rest /= 10;
    if rest == 0 {
      break;
    }
  }
  digit_li[at..]
    .windows(text.len())
    .any(|part| part == text.as_bytes())
}

/// Two names in the order of the table, without regard to the case: a scan of
/// bytes where both names are ASCII, and of chars where one is not.
fn name_cmp(a: &str, b: &str) -> Ordering {
  if a.is_ascii() && b.is_ascii() {
    return a
      .as_bytes()
      .iter()
      .map(u8::to_ascii_lowercase)
      .cmp(b.as_bytes().iter().map(u8::to_ascii_lowercase));
  }
  a.chars()
    .flat_map(char::to_lowercase)
    .cmp(b.chars().flat_map(char::to_lowercase))
}

/// The rows whose name or pid carries `text`, in the order of `by`: the heavy
/// ones first, the names from A.
pub fn proc_li<'a>(proc_li: &'a [Proc], by: ProcSort, text: &str) -> Vec<&'a Proc> {
  let text = text.trim().to_lowercase();
  let mut out: Vec<&Proc> = proc_li
    .iter()
    .filter(|proc| {
      text.is_empty() || ci_contains(&proc.name, &text) || pid_carries(proc.pid, &text)
    })
    .collect();
  match by {
    ProcSort::Cpu => out.sort_by(|a, b| b.cpu.total_cmp(&a.cpu)),
    ProcSort::Memory => out.sort_by_key(|proc| Reverse(proc.memory)),
    ProcSort::Name => out.sort_by(|a, b| name_cmp(&a.name, &b.name)),
    ProcSort::Pid => out.sort_by_key(|proc| proc.pid),
  }
  out
}
