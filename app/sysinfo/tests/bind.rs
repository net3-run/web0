//! The bindings against the host of the tests: every export of the plugin
//! runs through its entry with the slots the host fills, and the values it
//! keeps stay in a table of this process. The host itself is read for real,
//! so what the tests hold on every machine is the shape of what crosses, as
//! the test of the sampler does. The rounds of the watches follow the time
//! the tests drive, and not the load of the machine.

use core::{ffi::c_void, mem::size_of, ptr};
use std::{
  process::{Child, Command},
  sync::{
    Arc, Mutex, MutexGuard, OnceLock,
    atomic::{AtomicBool, Ordering},
  },
  thread,
  time::{Duration, Instant},
};

use web0_app_sysinfo::{
  bind::{api, sched_clock_advance, sched_clock_virtual, web0_plugin_main},
  sampler::MIN_PERIOD,
};
use web0_plugin::raw::{self, Env, Slot, SlotU};
use web0_plugin_test_host::{
  channel::{channel_drop, run_channel_calls},
  env, install,
  state::{Closure, Thrown, Value, lock_state, serial},
  value::{none_slot, str_slot, u32_slot, u64_slot, value_of},
};

/// The callback of a watch of the tests, as the ABI takes it.
type PushFn =
  unsafe extern "C" fn(*mut Env, *mut c_void, *const Slot, u32, *mut Slot) -> raw::Status;

/// Registers the plugin with the host of the tests, once.
fn register() {
  static REGISTERED: OnceLock<()> = OnceLock::new();
  REGISTERED.get_or_init(|| {
    let host = install();
    let mut plugin = raw::Plugin {
      abi_version: raw::ABI_VERSION,
      struct_size: size_of::<raw::Plugin>() as u32,
      plugin_name: ptr::null(),
      register_fn: None,
      context_created: None,
      context_destroyed: None,
    };
    // SAFETY: the host table is the one of the tests, and the table is local.
    assert_eq!(unsafe { web0_plugin_main(host, &mut plugin) }, raw::OK);
    let register_fn = plugin.register_fn.expect("the registration");
    // SAFETY: the registration only hands the descriptors over.
    assert_eq!(unsafe { register_fn(host) }, raw::OK);
  });
}

/// The pushes of the watches of the tests: the word each carried and the tag
/// of the watch that took it, in the order they ran.
fn push_li() -> MutexGuard<'static, Vec<(raw::Value, usize)>> {
  static PUSH_LI: Mutex<Vec<(raw::Value, usize)>> = Mutex::new(Vec::new());
  PUSH_LI.lock().unwrap_or_else(|poison| poison.into_inner())
}

/// How many pushes the watch `tag` took.
fn push_count(tag: usize) -> usize {
  push_li().iter().filter(|(_, found)| *found == tag).count()
}

/// The shortest period a watch of the tests takes, in milliseconds.
fn min_ms() -> u64 {
  u64::try_from(MIN_PERIOD.as_millis()).expect("a short interval")
}

/// The id of the newest channel the plugin made, which a watch keeps.
fn newest_channel_id() -> u64 {
  lock_state()
    .channel_li
    .last()
    .expect("a channel of the watch")
    .id
}

/// How many times the plugin let the channel `id` go: once for the channel of
/// a watch that stopped, and once more for the channel of the page the watch
/// had let go.
fn channel_drop_count(id: u64) -> usize {
  lock_state()
    .drop_li
    .iter()
    .filter(|dropped| **dropped == id)
    .count()
}

/// The callback of a watch of the tests: it names the value the push carried
/// and the tag of the watch that took it.
unsafe extern "C" fn on_push(
  _env: *mut Env,
  data: *mut c_void,
  arg_li: *const Slot,
  argc: u32,
  _ret: *mut Slot,
) -> raw::Status {
  if argc == 0 {
    return raw::OK;
  }
  let slot = unsafe { &*arg_li };
  if slot.tag == raw::TAG_VALUE {
    push_li().push((unsafe { slot.u.val }, data as usize));
  }
  raw::OK
}

/// The function of the page that counts the pushes of the watch `tag`.
fn push_fn_slot_with(tag: usize) -> Slot {
  push_slot_with(on_push, tag)
}

/// The function of the page that runs `call` with `data`.
fn push_slot_with(call: PushFn, data: usize) -> Slot {
  let mut state = lock_state();
  let at = state.closure_li.len();
  state.closure_li.push(Some(Closure {
    call,
    data,
    drop: None,
    dropped: 0,
  }));
  state.value_li.push(Some(Value::Fn(at)));
  Slot {
    tag: raw::TAG_FN,
    u: SlotU {
      val: state.value_li.len(),
    },
  }
}

/// How long a wait looks for a push that must not come: the rounds of the
/// scheduler follow the time the tests drive, so what is due has run long
/// before this is out, and the load of the machine gets the rope.
const QUIET: Duration = Duration::from_millis(100);

/// How long a wait looks for a push that is due: the move of the clock wakes
/// the scheduler at once, and only the read of the host the first round pays
/// for can stretch, so the limit ropes the load of the machine and waits out
/// no round.
const DUE: Duration = Duration::from_secs(10);

/// Runs the calls of the channels of the host until `done`, for at most
/// `limit` of the real clock. The host of the tests runs a call where the
/// test drives it, so the loop is the sequence of the context here; the
/// rounds of the scheduler follow the driven time, so the limit waits out no
/// round, and only ropes the load of the machine.
fn drive_until(limit: Duration, mut done: impl FnMut() -> bool) -> bool {
  let deadline = Instant::now() + limit;
  loop {
    run_channel_calls();
    if done() {
      return true;
    }
    if Instant::now() >= deadline {
      return false;
    }
    thread::sleep(Duration::from_millis(5));
  }
}

/// Runs one export of the plugin through its entry, with the slots of the
/// call, and answers the status and the slot it wrote.
fn call(desc: &raw::FnDesc, arg_li: &[Slot]) -> (raw::Status, Slot) {
  install();
  register();
  lock_state().thrown = None;
  let mut ret = none_slot();
  let entry = desc.entry.expect("the slow entry of the export");
  let status = unsafe {
    entry(
      env(),
      arg_li.as_ptr(),
      u32::try_from(arg_li.len()).expect("a short list"),
      &mut ret,
    )
  };
  (status, ret)
}

/// The value the slot of an answer names.
fn answered(slot: &Slot) -> Value {
  match slot.tag {
    raw::TAG_VALUE => value_of(unsafe { slot.u.val }).unwrap_or(Value::None),
    raw::TAG_U32 => Value::U32(unsafe { slot.u.u32 }),
    raw::TAG_U64 => Value::U64(unsafe { slot.u.u64 }),
    raw::TAG_BOOL => Value::Bool(unsafe { slot.u.b != 0 }),
    _ => Value::None,
  }
}

/// The text the call threw, where it threw.
fn thrown() -> Option<Thrown> {
  lock_state().thrown.clone()
}

/// The property `name` of the object `value` names, or nothing.
fn prop_of(value: &Value, name: &str) -> Option<Value> {
  let Value::Obj(map) = value else {
    return None;
  };
  let state = lock_state();
  map
    .iter()
    .find(|(key, _)| {
      usize::try_from(key.saturating_sub(1))
        .ok()
        .and_then(|at| state.key_li.get(at))
        .is_some_and(|text| text == name)
    })
    .map(|(_, value)| value.clone())
}

/// The elements of the array `value` names.
fn elem_of(value: &Value) -> Vec<Value> {
  let Value::Arr(items) = value else {
    return Vec::new();
  };
  items.iter().flatten().cloned().collect()
}

/// The bytes of the buffer `value` names.
fn bytes_of(value: &Value) -> Vec<u8> {
  let Value::Buf(at) = value else {
    return Vec::new();
  };
  lock_state().buf_li[*at].bytes.clone()
}

/// The number a value carries, as it crossed.
fn number_of(value: &Value) -> f64 {
  match value {
    Value::U32(number) => f64::from(*number),
    Value::U64(number) => *number as f64,
    Value::F64(number) => *number,
    other => panic!("a number was wanted, got {other:?}"),
  }
}

/// The table, as the pid, the name and the memory of every row.
fn table_of(desc: &raw::FnDesc, arg_li: &[Slot]) -> Vec<(u32, String, u64)> {
  let (status, ret) = call(desc, arg_li);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let table = answered(&ret);
  elem_of(&table)
    .into_iter()
    .map(|row| {
      let pid = match prop_of(&row, "pid") {
        Some(pid) => pid,
        other => panic!("the pid of a row is there, got {other:?}"),
      };
      let Value::U32(pid) = pid else {
        panic!("the pid of a row is a number, got {pid:?}");
      };
      let name = match prop_of(&row, "name") {
        Some(Value::Str(name)) => name,
        other => panic!("the name of a row is a text, got {other:?}"),
      };
      let Value::U64(memory) = prop_of(&row, "memory").unwrap_or(Value::None) else {
        panic!("the memory of a row is a number");
      };
      (pid, name, memory)
    })
    .collect()
}

#[test]
fn the_plugin_registers_the_exports_the_page_imports() {
  let _serial = serial();
  install();
  register();
  let mut registered = lock_state().registered.clone();
  registered.sort();
  registered.dedup();
  assert_eq!(
    registered,
    [
      "all",
      "cpu",
      "fan_li",
      "info",
      "memory",
      "net_li",
      "process_detail",
      "process_li",
      "temperature_li",
      "unavailable_li",
      "unwatch",
      "watch",
    ],
  );
}

#[test]
fn the_round_leaves_by_the_buffer_of_the_host() {
  let _serial = serial();

  // The header names the machine, and counts the cores the shares answer for.
  let (status, ret) = call(&api::__WEB0_FN_INFO, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let info = answered(&ret);
  // The architecture is a text the host names: nothing of it is empty.
  assert!(
    matches!(prop_of(&info, "arch"), Some(Value::Str(arch)) if !arch.is_empty()),
    "the architecture is a text, got {:?}",
    prop_of(&info, "arch")
  );
  let core_count = match prop_of(&info, "core_count") {
    Some(Value::U32(count)) if count >= 1 => usize::try_from(count).expect("cores"),
    other => panic!("the core count is a number over zero, got {other:?}"),
  };

  // The shares of the cores are the bytes of a buffer the host holds: the
  // plugin allocated in the sandbox of the host and committed, and copied
  // nothing out.
  let (before_commit, before_copy) = {
    let state = lock_state();
    (state.commit_calls, state.buf_new_calls)
  };
  let (status, ret) = call(&api::__WEB0_FN_ALL, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let (after_commit, after_copy) = {
    let state = lock_state();
    (state.commit_calls, state.buf_new_calls)
  };
  assert_eq!(after_commit - before_commit, 1, "one commit of the sandbox");
  assert_eq!(after_copy - before_copy, 0, "no copy on the way out");

  let round = answered(&ret);
  let shares = prop_of(&round, "cpu_li").expect("the shares of the cores");
  let bytes = bytes_of(&shares);
  assert_eq!(bytes.len(), core_count * size_of::<f32>());
  let share_li: Vec<f32> = bytes
    .as_chunks::<{ size_of::<f32>() }>()
    .0
    .iter()
    .map(|chunk| f32::from_ne_bytes(*chunk))
    .collect();
  assert_eq!(share_li.len(), core_count);
  assert!(share_li.iter().all(|share| (0.0..=1.0).contains(share)));

  // The round carries every list, in the shapes the page reads.
  for name in [
    "cpu",
    "load",
    "memory",
    "swap",
    "disk_li",
    "net_li",
    "temperature_li",
    "fan_li",
    "proc_count",
  ] {
    assert!(prop_of(&round, name).is_some(), "{name} is there");
  }
  let Value::F64(whole) = prop_of(&round, "cpu").expect("the share of the whole") else {
    panic!("the share of the whole is a number");
  };
  assert!((0.0..=1.0).contains(&whole));
  let load = prop_of(&round, "load").expect("the loads");
  assert_eq!(elem_of(&load).len(), 3);
  let fans = prop_of(&round, "fan_li").expect("the fans");
  assert!(elem_of(&fans).is_empty(), "sysinfo reads no fan");
  let proc_count = prop_of(&round, "proc_count").expect("the rows of the table");
  assert!(matches!(proc_count, Value::U32(_)));

  // The memory of a round agrees with itself, as the sampler counts it.
  for name in ["memory", "swap"] {
    let mem = prop_of(&round, name).expect(name);
    let total = prop_of(&mem, "total").expect("the total");
    let used = prop_of(&mem, "used").expect("the used");
    let available = prop_of(&mem, "available").expect("the available");
    assert_eq!(
      number_of(&used) + number_of(&available),
      number_of(&total),
      "{name} adds up"
    );
  }
  for disk in elem_of(&prop_of(&round, "disk_li").expect("the disks")) {
    assert!(
      number_of(&prop_of(&disk, "available").expect("the available"))
        <= number_of(&prop_of(&disk, "total").expect("the total"))
    );
  }

  // The getter of the shares alone crosses by the same buffer.
  let before = lock_state().commit_calls;
  let (status, ret) = call(&api::__WEB0_FN_CPU, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let commits = lock_state().commit_calls;
  assert_eq!(commits - before, 1);
  let cpu = answered(&ret);
  let shares = prop_of(&cpu, "cpu_li").expect("the shares of the cores");
  assert!(matches!(shares, Value::Buf(_)));
  assert_eq!(elem_of(&prop_of(&cpu, "load").expect("the loads")).len(), 3);
}

#[test]
fn the_table_answers_the_order_and_the_filter_it_is_given() {
  let _serial = serial();

  // Every read of the table sorts its own rows by the column it is given,
  // whatever round of the host it answers: the rounds of a machine under
  // load differ, and the order is what the column decides.
  let by_pid = table_of(&api::__WEB0_FN_PROCESS_LI, &[str_slot("pid")]);
  assert!(!by_pid.is_empty(), "the machine runs processes");
  let by_name = table_of(&api::__WEB0_FN_PROCESS_LI, &[str_slot("name")]);
  let by_memory = table_of(&api::__WEB0_FN_PROCESS_LI, &[str_slot("memory")]);
  let by_other = table_of(&api::__WEB0_FN_PROCESS_LI, &[str_slot("no-such-column")]);

  // The pid column is the pid in order; the name column is the name, without
  // regard to the case; the memory column is the memory, heavy first; a
  // column the table does not know falls to the memory.
  assert!(by_pid.windows(2).all(|pair| pair[0].0 <= pair[1].0));
  let lower = |name: &str| {
    name
      .chars()
      .flat_map(char::to_lowercase)
      .collect::<String>()
  };
  assert!(
    by_name
      .windows(2)
      .all(|pair| lower(&pair[0].1) <= lower(&pair[1].1))
  );
  assert!(by_memory.windows(2).all(|pair| pair[0].2 >= pair[1].2));
  assert!(by_other.windows(2).all(|pair| pair[0].2 >= pair[1].2));

  // The filter carries: the rows whose name carries the text, without regard
  // to the case, and the rows whose pid carries the digits of it. The row is
  // named from a round of its own, for a row of an older one may be gone.
  let current = table_of(&api::__WEB0_FN_PROCESS_LI, &[str_slot("pid")]);
  let (pid, name, _) = &current[0];
  let wanted = table_of(
    &api::__WEB0_FN_PROCESS_LI,
    &[str_slot("memory"), str_slot(&name.to_uppercase())],
  );
  assert!(!wanted.is_empty());
  assert!(
    wanted
      .iter()
      .all(|(_, found, _)| { lower(found) == lower(name) || lower(found).contains(&lower(name)) })
  );
  let wanted = table_of(
    &api::__WEB0_FN_PROCESS_LI,
    &[str_slot("pid"), str_slot(&pid.to_string())],
  );
  assert!(!wanted.is_empty());
  assert!(
    wanted
      .iter()
      .all(|(found, ..)| found.to_string().contains(&pid.to_string()))
  );

  // A text nothing carries filters everything out, and a filter left out is
  // the filter of nothing: two calls back to back answer the same table.
  assert!(
    table_of(
      &api::__WEB0_FN_PROCESS_LI,
      &[str_slot("pid"), str_slot("no-such-process-4451")]
    )
    .is_empty()
  );
  let plain = table_of(&api::__WEB0_FN_PROCESS_LI, &[str_slot("pid")]);
  let unfiltered = table_of(&api::__WEB0_FN_PROCESS_LI, &[str_slot("pid"), str_slot("")]);
  assert_eq!(plain, unfiltered);
}

#[test]
fn the_watch_pushes_and_stops_at_unwatch() {
  let _serial = serial();

  // The watch pushes the shape of the getter `all`, off the thread of the
  // page, at the shortest interval the plugin takes, on the time the tests
  // drive. The first push reads the host once; the rounds after it follow the
  // clock alone.
  sched_clock_virtual();
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("all"), u64_slot(min_ms()), push_fn_slot_with(0)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  assert!(id > 0);

  // The first push is due one period after the call, and no sooner: a move
  // that stops one millisecond short drives nothing.
  sched_clock_advance(min_ms() - 1);
  assert!(
    !drive_until(QUIET, || !push_li().is_empty()),
    "no push came before the first period"
  );
  sched_clock_advance(1);
  assert!(drive_until(DUE, || !push_li().is_empty()), "a push arrived");

  // The push of `all` is the shape of the getter: the shares cross as
  // numbers, not as the bytes of a buffer, which stays on the thread of the
  // page.
  run_channel_calls();
  let word = push_li().last().map(|(word, _)| *word).expect("a push");
  let push = value_of(word).expect("the push of the page");
  let shares = prop_of(&push, "cpu_li").expect("the shares of the push");
  assert!(matches!(shares, Value::Arr(_)));
  assert!(prop_of(&push, "proc_count").is_some());
  assert!(prop_of(&push, "memory").is_some());

  // `unwatch` stops the pushes, and answers whether a watch was stopped.
  let (status, ret) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(id)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(answered(&ret), Value::Bool(true));
  let (status, ret) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(id)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(answered(&ret), Value::Bool(false));

  // Nothing is pushed after the stop, past the pushes that were on their way:
  // the clock moves two virtual seconds on, and no round follows it.
  run_channel_calls();
  let stopped = push_li().len();
  sched_clock_advance(2_000);
  assert!(
    !drive_until(QUIET, || push_li().len() > stopped),
    "no push after the stop"
  );

  // A kind the plugin does not take is a TypeError, and a period under the
  // read interval of the cpu is out of range.
  let (status, _) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("bogus"), u64_slot(min_ms()), push_fn_slot_with(0)],
  );
  assert_eq!(status, raw::THROW);
  let thrown_out = thrown().expect("the kind threw");
  assert_eq!(thrown_out.kind, raw::ERR_KIND_TYPE);
  assert!(thrown_out.message.contains("all"));
  for ms in [0, min_ms() - 1] {
    let (status, _) = call(
      &api::__WEB0_FN_WATCH,
      &[str_slot("all"), u64_slot(ms), push_fn_slot_with(0)],
    );
    assert_eq!(status, raw::THROW, "{ms} ms was taken");
    let thrown_out = thrown().expect("the period threw");
    assert_eq!(thrown_out.kind, raw::ERR_KIND_RANGE, "{ms} ms");
  }
}

#[test]
fn the_getters_answer_while_a_watch_reads_the_host() {
  let _serial = serial();

  // A watch at the shortest period reads the host whenever the driven clock
  // lets the sampler read again: the moves of the clock keep the scheduler
  // ticking, and a read the sampler takes runs for what the machine takes.
  sched_clock_virtual();
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("all"), u64_slot(min_ms()), push_fn_slot_with(0)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  sched_clock_advance(min_ms());
  assert!(drive_until(DUE, || push_count(0) >= 1), "a push arrived");

  // The getters of the round answer from the round alone, which the read of
  // the watch does not hold: a getter that waited on that read would take the
  // read of the host per call, and the moves of the clock keep the watch
  // reading. The count stands on the wall, for what it measures is the lock,
  // and not the schedule.
  let started = Instant::now();
  let mut call_count = 0u32;
  while started.elapsed() < Duration::from_millis(300) {
    sched_clock_advance(min_ms());
    let (status, _) = call(&api::__WEB0_FN_MEMORY, &[]);
    assert_eq!(status, raw::OK, "{:?}", thrown());
    let (status, _) = call(&api::__WEB0_FN_CPU, &[]);
    assert_eq!(status, raw::OK, "{:?}", thrown());
    call_count += 1;
  }
  assert!(
    call_count >= 30,
    "the getters answered {call_count} times in 300ms"
  );

  // The read of `all` takes the sampler, which the watch holds for as long as
  // its own read takes: it waits that read out, and the bytes of the buffer
  // are filled after the sampler is let go.
  let started = Instant::now();
  let (status, ret) = call(&api::__WEB0_FN_ALL, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert!(started.elapsed() < Duration::from_secs(5));
  let shares = prop_of(&answered(&ret), "cpu_li").expect("the shares");
  assert!(matches!(shares, Value::Buf(_)));

  let (status, ret) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(id)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(answered(&ret), Value::Bool(true));
}

#[test]
fn the_first_round_takes_the_zero_rates_of_a_first_read() {
  let _serial = serial();

  // The header makes the sampler. The first round then comes from the first
  // getter, with the zero rates of a first read: the time the rates are
  // counted over starts with that read, and not with one before it.
  let (status, _) = call(&api::__WEB0_FN_INFO, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let started = Instant::now();
  let (status, ret) = call(&api::__WEB0_FN_MEMORY, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  // A read of the host takes what the machine takes; the round it answers is
  // the one of a read with nothing behind it.
  assert!(started.elapsed() < Duration::from_secs(5));

  let disk_li = elem_of(&prop_of(&answered(&ret), "disk_li").expect("the disks"));
  assert!(!disk_li.is_empty(), "the host mounts a disk");
  for disk in &disk_li {
    assert_eq!(
      number_of(&prop_of(disk, "read_rate").expect("the read rate")),
      0.0
    );
    assert_eq!(
      number_of(&prop_of(disk, "write_rate").expect("the write rate")),
      0.0
    );
  }
  let (status, ret) = call(&api::__WEB0_FN_NET_LI, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let net_li = elem_of(&answered(&ret));
  assert!(!net_li.is_empty(), "the host has an interface");
  for net in &net_li {
    assert_eq!(
      number_of(&prop_of(net, "recv_rate").expect("the recv rate")),
      0.0
    );
    assert_eq!(
      number_of(&prop_of(net, "send_rate").expect("the send rate")),
      0.0
    );
  }
}

#[test]
fn the_watch_lets_its_channel_go_when_it_is_stopped() {
  let _serial = serial();

  // A watch of a long period waits on the scheduler condvar, and `unwatch`
  // takes its entry and lets its channel go at once: no slice of a sleep
  // stands between the stop and the drop.
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("all"), u64_slot(60_000), push_fn_slot_with(0)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  let channel = newest_channel_id();
  assert_eq!(channel_drop_count(channel), 0);
  let started = Instant::now();
  let (status, ret) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(id)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(answered(&ret), Value::Bool(true));
  assert_eq!(
    channel_drop_count(channel),
    1,
    "the watch let its channel go"
  );
  assert!(
    started.elapsed() < Duration::from_millis(50),
    "the stop took {:?}, a slice of the sleep of 1507 was 250 ms",
    started.elapsed()
  );
}

#[test]
fn the_watches_share_one_scheduler_and_keep_their_periods() {
  let _serial = serial();

  // Three watches of three periods, on one scheduler and on the time the
  // tests drive: two virtual seconds hold ten rounds of the shortest watch,
  // two of the middle and one of the longest, whatever the machine does. The
  // first round reads the host once; the rounds after it follow the clock
  // alone.
  sched_clock_virtual();
  let short = min_ms();
  let mid = short * 5;
  let long = short * 10;
  let mut id_li = Vec::new();
  for (tag, ms) in [(0, short), (1, mid), (2, long)] {
    let (status, ret) = call(
      &api::__WEB0_FN_WATCH,
      &[str_slot("cpu"), u64_slot(ms), push_fn_slot_with(tag)],
    );
    assert_eq!(status, raw::OK, "{:?}", thrown());
    let Value::U64(id) = answered(&ret) else {
      panic!("the watch answers its id");
    };
    id_li.push(id);
  }

  // The first round of each is one period after its call, and no sooner: a
  // move that stops one millisecond short drives nothing.
  sched_clock_advance(short - 1);
  assert!(
    !drive_until(QUIET, || !push_li().is_empty()),
    "no watch pushed before its first period"
  );

  // From there, one move of the shortest period drives exactly one round of
  // it, and the rounds of the others exactly where their periods fall: the
  // counts stand on the time the test drove, not on the wall.
  for step in 1..=10usize {
    sched_clock_advance(short);
    let (short_want, mid_want, long_want) = (step, step / 5, step / 10);
    assert!(
      drive_until(DUE, || {
        push_count(0) == short_want && push_count(1) == mid_want && push_count(2) == long_want
      }),
      "round {step} pushed {}, {} and {}",
      push_count(0),
      push_count(1),
      push_count(2),
    );
    // Nothing is on its way: the round ran where the test drove it.
    run_channel_calls();
    assert_eq!(push_count(0), short_want, "round {step} kept its period");
    assert_eq!(push_count(1), mid_want);
    assert_eq!(push_count(2), long_want);
  }
  assert_eq!(push_count(0), 10, "ten rounds to the two virtual seconds");
  assert_eq!(push_count(1), 2);
  assert_eq!(push_count(2), 1);

  // `unwatch` takes the rounds with the watch: the clock moves on for ten
  // long periods, and nothing pushes again.
  for id in id_li {
    let (status, ret) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(id)]);
    assert_eq!(status, raw::OK, "{:?}", thrown());
    assert_eq!(answered(&ret), Value::Bool(true));
  }
  run_channel_calls();
  let stopped = push_li().len();
  sched_clock_advance(long * 10);
  assert!(
    !drive_until(QUIET, || push_li().len() > stopped),
    "no push after the stop"
  );
}

#[test]
fn the_watch_that_cannot_push_reports_the_error_and_stops() {
  let _serial = serial();

  // A push the host refuses ends the watch: the page hears of it through the
  // channel, in place of the round, and the id names no watch after that. The
  // rounds follow the time the tests drive.
  sched_clock_virtual();
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("fan_li"), u64_slot(min_ms()), push_fn_slot_with(0)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  let channel = newest_channel_id();
  sched_clock_advance(min_ms());
  assert!(drive_until(DUE, || push_count(0) == 1), "a push arrived");

  // The host refuses the next push, and the one after it carries the error.
  lock_state().refuse_emits = 1;
  sched_clock_advance(min_ms());
  assert!(drive_until(DUE, || push_count(0) == 2), "the error arrived");
  let word = push_li()
    .last()
    .map(|(word, _)| *word)
    .expect("the error push");
  let push = value_of(word).expect("the push of the page");
  match prop_of(&push, "error") {
    Some(Value::Str(error)) => assert!(!error.is_empty(), "the error names itself"),
    other => panic!("the push of the error is a text, got {other:?}"),
  }

  // The channel outlives the call of the error alone: the scheduler lets it go
  // where the call ran, and not after a grace of 250 ms.
  let started = Instant::now();
  assert!(
    drive_until(Duration::from_millis(250), || channel_drop_count(channel)
      == 1),
    "the channel of the report was let go"
  );
  assert!(
    started.elapsed() < Duration::from_millis(200),
    "the report waited {:?}",
    started.elapsed()
  );

  // The watch is over: `unwatch` has nothing left to stop.
  let (status, ret) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(id)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(
    answered(&ret),
    Value::Bool(false),
    "the entry left the table"
  );
}

#[test]
fn the_watch_that_cannot_push_leaves_the_table() {
  let _serial = serial();

  // The page lets the callback of the watch go, as a closed context does: the
  // round after it cannot be pushed, and the watch ends, letting its entry,
  // its thread and its channel go instead of sleeping on. The rounds follow
  // the time the tests drive.
  sched_clock_virtual();
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("fan_li"), u64_slot(min_ms()), push_fn_slot_with(0)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  let channel = newest_channel_id();
  sched_clock_advance(min_ms());
  assert!(drive_until(DUE, || push_count(0) == 1), "a push arrived");
  // The page drops the channel: the push after this one fails.
  unsafe { channel_drop(channel) };

  // The watch lets its channel go once more, and takes its entry with it: what
  // is left of the id names no watch.
  sched_clock_advance(min_ms());
  assert!(
    drive_until(DUE, || channel_drop_count(channel) >= 2),
    "the watch closed its end"
  );
  let (status, ret) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(id)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(
    answered(&ret),
    Value::Bool(false),
    "the entry left the table"
  );
}

#[test]
fn the_readings_hold_together_like_the_ones_of_the_sampler() {
  let _serial = serial();

  // The lists the platform does not give are named, and the fans are one of
  // them everywhere: `sysinfo` reads no fan.
  let (status, ret) = call(&api::__WEB0_FN_UNAVAILABLE_LI, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let names: Vec<String> = elem_of(&answered(&ret))
    .into_iter()
    .map(|name| match name {
      Value::Str(name) => name,
      other => panic!("the name of a list is a text, got {other:?}"),
    })
    .collect();
  assert!(names.contains(&"fan_li".to_owned()));

  // The detail of a row of the table is the same process: the rows are of one
  // round, and a row the read past let go is no good to the detail, so the
  // first row that still stands names itself.
  let by_pid = table_of(&api::__WEB0_FN_PROCESS_LI, &[str_slot("pid")]);
  let mut named = false;
  for (pid, name, _) in &by_pid {
    let (status, ret) = call(&api::__WEB0_FN_PROCESS_DETAIL, &[u32_slot(*pid)]);
    assert_eq!(status, raw::OK, "{:?}", thrown());
    if answered(&ret) == Value::None {
      continue;
    }
    let detail = answered(&ret);
    assert_eq!(prop_of(&detail, "pid"), Some(Value::U32(*pid)));
    assert_eq!(prop_of(&detail, "name"), Some(Value::Str(name.clone())));
    for name in [
      "status",
      "cmd",
      "exe",
      "cwd",
      "parent_pid",
      "read_rate",
      "write_rate",
      "virtual_memory",
      "start_time",
      "accumulated_cpu_time",
    ] {
      assert!(prop_of(&detail, name).is_some(), "{name} is there");
    }
    named = true;
    break;
  }
  assert!(named, "a row of the table stands for its detail");

  // A pid nothing runs under has no detail, and the answer of nothing is the
  // empty slot, which the page reads as undefined.
  let (status, ret) = call(&api::__WEB0_FN_PROCESS_DETAIL, &[u32_slot(u32::MAX)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_NONE);
}

/// A process the round of the getters has never seen, for a test to name: the
/// rounds before it ran hold no such row, so the only way a getter names it
/// is a read of the host after it spawned.
struct AChild {
  pid: u32,
  child: Child,
}

impl AChild {
  /// Spawns a child that stands still for a while, longer than a test runs.
  fn spawn() -> Self {
    let child = Command::new("/bin/sleep")
      .arg("300")
      .spawn()
      .expect("a child the host lets the tests run");
    let pid = child.id();
    Self { pid, child }
  }
}

impl Drop for AChild {
  fn drop(&mut self) {
    // The child stands for the test and no longer: a stop it survives is
    // nothing the test owes it.
    let _ = self.child.kill();
    let _ = self.child.wait();
  }
}

#[test]
fn the_getters_read_the_host_again_while_a_watch_of_the_cpu_keeps_ticking() {
  let _serial = serial();

  // The header makes the sampler, and the round of the getters stands from a
  // first read: a child spawned now is in no round of it.
  let (status, _) = call(&api::__WEB0_FN_INFO, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());

  // A watch of the cpu keeps ticking on the driven clock, at twice the pace
  // of the wall, from a thread of its own: its rounds replace the round of
  // the getters, and none of them anchors the span of the getters anew. The
  // getters poll the way a page polls, once a second, so a poll of theirs
  // lands inside the span only while a watch anchors it.
  sched_clock_virtual();
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("cpu"), u64_slot(min_ms()), push_fn_slot_with(0)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  let stop = Arc::new(AtomicBool::new(false));
  let stop_watch = Arc::clone(&stop);
  let ticker = thread::spawn(move || {
    while !stop_watch.load(Ordering::Relaxed) {
      sched_clock_advance(min_ms() / 5);
      thread::sleep(Duration::from_millis(20));
    }
  });
  sched_clock_advance(min_ms());
  assert!(drive_until(DUE, || push_count(0) >= 1), "a push arrived");

  // A child spawns into a round that has no row for it: the polls of the
  // getter name it only where a read of the getters ran past the span of the
  // round. The polls of a second stand inside the span of the round the
  // watch left, and answer nothing.
  let child = AChild::spawn();

  let deadline = Instant::now() + Duration::from_millis(1200);
  let mut seen = false;
  while Instant::now() < deadline {
    let (status, ret) = call(&api::__WEB0_FN_PROCESS_DETAIL, &[u32_slot(child.pid)]);
    assert_eq!(status, raw::OK, "{:?}", thrown());
    if ret.tag != raw::TAG_NONE {
      seen = true;
      break;
    }
    thread::sleep(Duration::from_millis(500));
  }
  stop.store(true, Ordering::Relaxed);
  let _ = ticker.join();
  assert!(
    seen,
    "the getter named the child of the span it read past the ticking"
  );

  let (status, ret) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(id)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(answered(&ret), Value::Bool(true));
}

#[test]
fn the_watches_of_the_info_and_the_fans_push_their_rounds() {
  let _serial = serial();

  // The rounds of the info and of the fans demand no shard of the host: they
  // answer what the sampler stands on, and push it as often as the clock
  // moves, with nothing read between the pushes. That nothing is read is what
  // the sampler holds where it is tested; here the pushes stand.
  sched_clock_virtual();
  let mut id_li = Vec::new();
  for (tag, kind) in [(0usize, "info"), (1, "fan_li")] {
    let (status, ret) = call(
      &api::__WEB0_FN_WATCH,
      &[str_slot(kind), u64_slot(min_ms()), push_fn_slot_with(tag)],
    );
    assert_eq!(status, raw::OK, "{:?}", thrown());
    let Value::U64(id) = answered(&ret) else {
      panic!("the watch answers its id");
    };
    id_li.push(id);
  }

  // Six moves of the clock drive six rounds of both watches, in step.
  for rounds in 1..=6 {
    sched_clock_advance(min_ms());
    assert!(
      drive_until(DUE, || push_count(0) >= rounds && push_count(1) >= rounds),
      "round {rounds} pushed for the info and the fans: {} and {}",
      push_count(0),
      push_count(1),
    );
  }

  for id in id_li {
    let (status, ret) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(id)]);
    assert_eq!(status, raw::OK, "{:?}", thrown());
    assert_eq!(answered(&ret), Value::Bool(true));
  }
}
