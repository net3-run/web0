//! The arithmetic of the sampler on numbers, then the shape of what it reads
//! from the host it runs on.

use std::{cmp::Reverse, sync::Arc, thread, time::Duration};

use web0_app_sysinfo::sampler::{
  NEED_ALL, NEED_CPU, NEED_MEMORY, PROC_MAX, Proc, ProcSort, Sampler, UNAVAILABLE_LI, heaviest,
  memory, proc_li, rate,
};

fn proc(pid: u32, name: &str, cpu: f32, memory: u64) -> Proc {
  Proc {
    pid,
    name: name.into(),
    cpu,
    memory,
    status: String::new(),
    run_time: 0,
  }
}

#[test]
fn a_count_over_a_time_is_a_rate_and_no_time_is_no_rate() {
  assert_eq!(rate(3000, Duration::from_millis(1500)), 2000);
  assert_eq!(rate(3000, Duration::ZERO), 0);
  // Less than a byte a second rounds to nothing, never to a negative count.
  assert_eq!(rate(1, Duration::from_secs(10)), 0);
}

#[test]
fn the_memory_adds_up_whatever_the_host_counts() {
  let used = memory(1000, 250);
  assert_eq!((used.total, used.used, used.available), (1000, 750, 250));
  // More available than there is: the host counts a page twice.
  let odd = memory(1000, 1200);
  assert_eq!((odd.used, odd.available), (0, 1000));
  let none = memory(0, 0);
  assert_eq!((none.total, none.used, none.available), (0, 0, 0));
}

#[test]
fn the_table_sorts_by_every_column_and_filters_by_name_or_pid() {
  let table = [
    proc(3, "Zed", 0.1, 300),
    proc(1, "alpha", 0.5, 100),
    proc(2, "Beta", 0.5, 200),
  ];
  let pid_li = |by: ProcSort, text: &str| -> Vec<u32> {
    proc_li(&table, by, text)
      .into_iter()
      .map(|proc| proc.pid)
      .collect()
  };
  // Equal usage keeps the order of the table: the sort is stable.
  assert_eq!(pid_li(ProcSort::Cpu, ""), [1, 2, 3]);
  assert_eq!(pid_li(ProcSort::Memory, ""), [3, 2, 1]);
  assert_eq!(pid_li(ProcSort::Name, ""), [1, 2, 3]);
  assert_eq!(pid_li(ProcSort::Pid, ""), [1, 2, 3]);
  assert_eq!(pid_li(ProcSort::Memory, "  bETA "), [2]);
  // A number matches the pid as well as the name.
  assert_eq!(pid_li(ProcSort::Pid, "3"), [3]);
  assert_eq!(pid_li(ProcSort::Pid, "   ").len(), 3);
  assert!(pid_li(ProcSort::Pid, "nothing").is_empty());
  // The widest pid a `u32` holds, matched by a piece of it and by all of it.
  let wide = [proc(u32::MAX, "wide", 0.0, 1)];
  assert_eq!(proc_li(&wide, ProcSort::Pid, "9672").len(), 1);
  assert_eq!(proc_li(&wide, ProcSort::Pid, "4294967295").len(), 1);
  assert!(proc_li(&wide, ProcSort::Pid, "9999").is_empty());
}

#[test]
fn a_read_inside_the_interval_answers_the_round_of_the_read_before() {
  let mut sampler = Sampler::new().expect("a sampler");
  // An interval of an hour, which no load of a machine the tests share runs
  // out between two reads: every read below lands inside the interval, and
  // the round of the first answers all of them unchanged, with neither a
  // read of the host nor a wait. Whatever an implementation of waits or of
  // fresh reads did here, it would come back changed or it would not come
  // back within the hour, so the assertion holds whatever the clock does.
  sampler.period = Duration::from_secs(60 * 60);
  let first = sampler.sample();
  for _ in 0..64 {
    assert_eq!(sampler.sample(), first);
  }
  // The interval is what tells the reads apart: inside it nothing runs and
  // the round stands, out of it the host is read again.
  assert!(sampler.sample_ready(NEED_ALL).is_none());
  sampler.period = Duration::ZERO;
  assert!(sampler.sample_ready(NEED_ALL).is_some());
}

/// The place of a demand bit in the seams of the sampler.
fn shard_of(need: u32) -> usize {
  need.trailing_zeros() as usize
}

#[test]
fn a_round_of_the_cpu_alone_carries_the_shards_it_never_reads() {
  // An interval of nothing: every shard a round demands is due, so what a
  // demand leaves out is left out by the demand and not by the clock.
  let mut sampler = Sampler::new().expect("a sampler");
  sampler.period = Duration::ZERO;
  let full = sampler.sample();
  assert!(sampler.refreshed_li.iter().all(|count| *count == 1));

  // The round of the cpu alone: the usage and the loads refresh again, and
  // every shard the demand leaves out carries the Arc of the round before,
  // with nothing read and nothing copied, and the values of the round before.
  let cpu = sampler
    .sample_ready(NEED_CPU)
    .expect("the cpu shard is due");
  for (shard, count) in sampler.refreshed_li.iter().enumerate() {
    if shard == shard_of(NEED_CPU) {
      assert_eq!(*count, 2, "the cpu refreshed again");
    } else {
      assert_eq!(*count, 1, "the shard stood");
    }
  }
  assert!(Arc::ptr_eq(&cpu.disk_li, &full.disk_li));
  assert!(Arc::ptr_eq(&cpu.net_li, &full.net_li));
  assert!(Arc::ptr_eq(&cpu.temperature_li, &full.temperature_li));
  assert!(Arc::ptr_eq(&cpu.proc_li, &full.proc_li));
  assert_eq!((cpu.memory, cpu.swap), (full.memory, full.swap));
  // The cpu is of the round that refreshed it: the cores of the machine, and
  // the shares of a read.
  assert_eq!(cpu.cpu_li.len(), full.cpu_li.len());
  assert!((0.0..=1.0).contains(&cpu.cpu));

  // A full round after reads the shards the cpu round left standing: each
  // shard takes a new Arc, so a round that carried is told from a round that
  // refreshed and came back with the very same values.
  let whole = sampler.sample();
  for (shard, count) in sampler.refreshed_li.iter().enumerate() {
    if shard == shard_of(NEED_CPU) {
      assert_eq!(*count, 3, "the cpu refreshed with the rest");
    } else {
      assert_eq!(*count, 2, "the shard refreshed once more");
    }
  }
  assert!(!Arc::ptr_eq(&whole.proc_li, &cpu.proc_li));
}

#[test]
fn the_cpu_fields_of_a_masked_round_are_the_ones_a_full_round_reads() {
  // An interval of nothing: the two rounds refresh the cpu one after the
  // other, both inside the interval of the cpu itself, and `sysinfo` answers
  // the usage of the read before to a read that comes sooner, so the masked
  // round and the full round read the very same numbers of the cpu.
  let mut sampler = Sampler::new().expect("a sampler");
  sampler.period = Duration::ZERO;
  sampler.sample();

  let cpu = sampler
    .sample_ready(NEED_CPU)
    .expect("the cpu shard is due");
  let whole = sampler.sample();
  assert_eq!(cpu.cpu_li, whole.cpu_li);
  assert_eq!((cpu.cpu, cpu.load), (whole.cpu, whole.load));
}

#[test]
fn the_top_of_the_table_is_what_the_whole_of_it_sorts_to() {
  // More rows than the table keeps, and weights that repeat every 37 rows:
  // each weight is carried by about 27 rows, so the cut of 400 falls inside
  // the block of the weight at the cut, not between two blocks. Which of
  // that block's rows are kept is the place of a row deciding, and the
  // equality below pins the decision down: without the place, the pick
  // could answer a different set of the same weight.
  let all: Vec<Proc> = (0..1000)
    .map(|row| proc(row as u32, "x", 0.0, (row % 37) as u64 * 4096))
    .collect();
  let mut whole = all.clone();
  whole.sort_by_key(|proc| Reverse(proc.memory));
  whole.truncate(PROC_MAX);
  let kept = heaviest(all.iter(), PROC_MAX, |proc| proc.memory, Proc::clone);
  assert_eq!(kept, whole);

  // The data keeps its word: rows of a weight heavier than the one at the
  // cut are fewer than the cut, and rows of that weight run past it, so the
  // tie spans the cut and the tiebreak decides membership here.
  let cut = whole[PROC_MAX - 1].memory;
  let above = all.iter().filter(|proc| proc.memory > cut).count();
  let equal = all.iter().filter(|proc| proc.memory == cut).count();
  assert!(above < PROC_MAX && above + equal > PROC_MAX);

  // A table smaller than the cut keeps every row, in the order of the
  // columns, and a cut of none keeps none.
  let few = [
    proc(1, "a", 0.0, 3),
    proc(2, "b", 0.0, 1),
    proc(3, "c", 0.0, 2),
  ];
  assert_eq!(
    heaviest(few.iter(), PROC_MAX, |proc| proc.memory, Proc::clone),
    [few[0].clone(), few[2].clone(), few[1].clone()]
  );
  assert!(heaviest(few.iter(), 0, |proc| proc.memory, Proc::clone).is_empty());
}

#[test]
fn the_text_is_found_across_a_letter_of_two_bytes() {
  // `É` in lower case is one char of two bytes: the scan steps by char.
  let table = [proc(1, "Éditeur", 0.0, 1), proc(2, "edit", 0.0, 1)];
  let found: Vec<u32> = proc_li(&table, ProcSort::Pid, "éd")
    .into_iter()
    .map(|proc| proc.pid)
    .collect();
  assert_eq!(found, [1]);
}

#[test]
fn the_host_is_read_twice_and_the_readings_hold_together() {
  // Nothing is asserted about the values: a machine differs from the next.
  // What holds everywhere is the shape of what is read.
  let mut sampler = Sampler::new().expect("a sampler");
  let first = sampler.sample();
  thread::sleep(sysinfo::MINIMUM_CPU_UPDATE_INTERVAL);
  let second = sampler.sample();

  assert_eq!(sampler.info().core_count, second.cpu_li.len().max(1));
  assert_eq!(first.cpu_li.len(), second.cpu_li.len());
  assert!(second.cpu_li.iter().all(|cpu| (0.0..=1.0).contains(cpu)));
  assert!((0.0..=1.0).contains(&second.cpu));
  assert!(second.load.iter().all(|load| *load >= 0.0));
  for memory in [second.memory, second.swap] {
    assert_eq!(memory.used + memory.available, memory.total);
  }
  assert!(
    second
      .disk_li
      .iter()
      .all(|disk| disk.available <= disk.total)
  );
  assert!(second.proc_li.len() <= PROC_MAX);
  assert!(
    second
      .proc_li
      .windows(2)
      .all(|pair| pair[0].memory >= pair[1].memory)
  );
  assert!(
    second
      .proc_li
      .iter()
      .all(|proc| (0.0..=1.0).contains(&proc.cpu))
  );
  // `sysinfo` reads no fan: the page is told so, and shows nothing there.
  assert!(UNAVAILABLE_LI.contains(&"fan_li"));
  // The detail of a row of the table is the same process, with a pid.
  if let Some(row) = second.proc_li.first() {
    let detail = sampler
      .process_detail(row.pid)
      .expect("the process is there");
    assert_eq!(
      (detail.pid, detail.name.as_str()),
      (row.pid, row.name.as_str())
    );
  }
  // A pid nothing runs under has no detail.
  assert!(sampler.process_detail(u32::MAX).is_none());
}

#[test]
fn a_demand_of_no_shard_reads_nothing_at_all() {
  // An interval of nothing, so every shard a round names would refresh: what
  // a demand of no shard leaves out is left out by the demand alone.
  let mut sampler = Sampler::new().expect("a sampler");
  sampler.period = Duration::ZERO;
  let full = sampler.sample();
  assert!(sampler.refreshed_li.iter().all(|count| *count == 1));
  // The rounds of the info and of the fans demand no shard at all: nothing
  // refreshes, and what answers them is the round of the read before.
  assert!(sampler.sample_ready(0).is_none());
  assert!(sampler.refreshed_li.iter().all(|count| *count == 1));
  assert_eq!(sampler.standing(), full);
}

#[test]
fn the_memory_shard_refreshes_when_its_span_is_out() {
  // An interval of nothing, so the memory shard of every round is due: a
  // demand of the memory alone refreshes the memory alone, and leaves the
  // other shards standing. What the numbers answer is the host of the moment
  // the read ran; on a machine whose memory stands still they stand still
  // too, and the count of the refreshes is what tells a refresh from a
  // carry.
  let mut sampler = Sampler::new().expect("a sampler");
  sampler.period = Duration::ZERO;
  sampler.sample();
  let mem = sampler
    .sample_ready(NEED_MEMORY)
    .expect("the memory shard is due");
  for (shard, count) in sampler.refreshed_li.iter().enumerate() {
    if shard == shard_of(NEED_MEMORY) {
      assert_eq!(*count, 2, "the memory refreshed again");
    } else {
      assert_eq!(*count, 1, "the shard stood");
    }
  }
  assert_eq!(
    mem.memory.used + mem.memory.available,
    mem.memory.total,
    "the memory of the read adds up"
  );
}
