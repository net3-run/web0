//! The bindings against the host of the tests: every export of the plugin
//! runs through its entry with the slots the host fills, and the values it
//! keeps stay in a table of this process. The host itself is read for real,
//! so what the tests hold on every machine is the shape of what crosses, as
//! the test of the sampler does.

use core::{
  ffi::{CStr, c_char, c_void},
  mem::size_of,
  ptr,
  slice::from_raw_parts,
};
use std::{
  collections::BTreeMap,
  sync::{
    Mutex, MutexGuard, OnceLock,
    atomic::{AtomicBool, AtomicUsize, Ordering},
  },
  thread,
  time::{Duration, Instant},
};

use web0_app_sysinfo::{
  bind::{api, web0_plugin_main},
  sampler::MIN_PERIOD,
};
use web0_plugin::{
  entry,
  raw::{self, Env, Host, Slot, SlotU, Str, Tag},
};

// The values of the host of the tests.

/// A value the host of the tests holds.
#[derive(Clone, Debug, PartialEq)]
enum Value {
  Bool(bool),
  U32(u32),
  U64(u64),
  F64(f64),
  Str(String),
  Obj(BTreeMap<u32, Value>),
  Arr(Vec<Option<Value>>),
  /// The buffer `at` of the host.
  Buf(usize),
  /// The function `at` of the tests.
  Fn(usize),
  None,
}

/// What a call threw, as the host of the tests keeps it.
#[derive(Clone, Debug, PartialEq)]
struct Thrown {
  kind: raw::ErrKind,
  message: String,
}

/// The function of the tests a value of the host names, and the data it
/// carries.
struct Closure {
  call: raw::ClosureCall,
  data: usize,
}

/// The function of the page a channel of the tests keeps.
struct Channel {
  id: u64,
  value: raw::Value,
  closed: bool,
}

/// One push a channel of the tests carries, not run yet.
#[derive(Clone, Copy)]
struct Emit {
  id: u64,
  data: usize,
  run: Option<raw::ChannelRun>,
  drop: Option<raw::DropFn>,
  done: bool,
}

/// The state of the host of the tests.
#[derive(Default)]
struct State {
  value_li: Vec<Option<Value>>,
  key_li: Vec<String>,
  retain_li: Vec<Box<str>>,
  thrown: Option<Thrown>,
  registered: Vec<String>,
  closure_li: Vec<Option<Closure>>,
  buf_li: Vec<Vec<u8>>,
  pending_li: BTreeMap<u64, Vec<u8>>,
  next_token: u64,
  commit_calls: usize,
  buf_new_calls: usize,
  channel_li: Vec<Channel>,
  emit_li: Vec<Emit>,
  next_channel_id: u64,
  /// The channels the plugin let go, in the order it let them go.
  drop_li: Vec<u64>,
  /// The pushes the host refuses before it takes one again.
  refuse_emits: usize,
}

fn state() -> &'static Mutex<State> {
  static STATE: OnceLock<Mutex<State>> = OnceLock::new();
  STATE.get_or_init(|| Mutex::new(State::default()))
}

/// The state, locked. A test that fails inside the lock poisons it, and the
/// tests of one process go on with what is there.
fn lock_state() -> MutexGuard<'static, State> {
  state().lock().unwrap_or_else(|poison| poison.into_inner())
}

/// A test of the file runs alone: the state of the host is one for the
/// process.
fn serial() -> MutexGuard<'static, ()> {
  static TEST: Mutex<()> = Mutex::new(());
  TEST.lock().unwrap_or_else(|poison| poison.into_inner())
}

/// The value a word of the host names.
fn value_of(word: raw::Value) -> Option<Value> {
  let state = lock_state();
  let at = word.checked_sub(1)?;
  state.value_li.get(at).cloned().flatten()
}

/// Puts a value of the host away, and answers its word.
fn push(value: Value) -> raw::Value {
  let mut state = lock_state();
  state.value_li.push(Some(value));
  state.value_li.len()
}

/// The env of a call of the tests. The host calls ignore it.
fn env() -> *mut Env {
  ptr::NonNull::<Env>::dangling().as_ptr()
}

/// An empty slot.
fn none_slot() -> Slot {
  Slot {
    tag: raw::TAG_NONE,
    u: SlotU { u64: 0 },
  }
}

/// The slot of a value word.
fn value_slot(word: raw::Value) -> Slot {
  Slot {
    tag: raw::TAG_VALUE,
    u: SlotU { val: word },
  }
}

/// The slot of a text of the call, whose bytes the host keeps.
fn str_slot(text: &str) -> Slot {
  let bytes: Box<str> = Box::from(text);
  let slot = Slot {
    tag: raw::TAG_STR,
    u: SlotU {
      str: Str {
        data: bytes.as_ptr().cast(),
        len: bytes.len(),
      },
    },
  };
  lock_state().retain_li.push(bytes);
  slot
}

/// The slot of a count of milliseconds.
fn u64_slot(value: u64) -> Slot {
  Slot {
    tag: raw::TAG_U64,
    u: SlotU { u64: value },
  }
}

/// The slot of a pid.
fn u32_slot(value: u32) -> Slot {
  Slot {
    tag: raw::TAG_U32,
    u: SlotU { u32: value },
  }
}

// The host calls, in the order of the table of the ABI.

unsafe extern "C" fn add_fn(_host: *const Host, desc: *const raw::FnDesc) -> raw::Status {
  let name = unsafe { CStr::from_ptr((*desc).name) };
  lock_state()
    .registered
    .push(name.to_string_lossy().into_owned());
  raw::OK
}

unsafe extern "C" fn add_obj(_host: *const Host, _desc: *const raw::ObjDesc) -> raw::Status {
  raw::OK
}

unsafe extern "C" fn key_intern(_env: *mut Env, key: *const c_char, len: usize) -> u32 {
  let bytes = unsafe { from_raw_parts(key.cast::<u8>(), len) };
  let text = String::from_utf8_lossy(bytes).into_owned();
  let mut state = lock_state();
  if let Some(at) = state.key_li.iter().position(|key| *key == text) {
    return u32::try_from(at).expect("a short table") + 1;
  }
  state.key_li.push(text);
  u32::try_from(state.key_li.len()).expect("a short table")
}

unsafe extern "C" fn obj_new(_env: *mut Env) -> raw::Value {
  push(Value::Obj(BTreeMap::new()))
}

/// The value a slot carries, as the host of the tests keeps it.
fn slot_value(slot: &Slot) -> Value {
  match slot.tag {
    raw::TAG_NONE => Value::None,
    raw::TAG_BOOL => Value::Bool(unsafe { slot.u.b } != 0),
    raw::TAG_U32 => Value::U32(unsafe { slot.u.u32 }),
    raw::TAG_U64 => Value::U64(unsafe { slot.u.u64 }),
    raw::TAG_F64 => Value::F64(unsafe { slot.u.f64 }),
    raw::TAG_STR => {
      let (data, len) = unsafe { (slot.u.str.data, slot.u.str.len) };
      Value::Str(if data.is_null() || len == 0 {
        String::new()
      } else {
        let bytes = unsafe { from_raw_parts(data.cast::<u8>(), len) };
        String::from_utf8_lossy(bytes).into_owned()
      })
    }
    raw::TAG_VALUE | raw::TAG_FN => value_of(unsafe { slot.u.val }).unwrap_or(Value::None),
    _ => Value::None,
  }
}

/// Writes `value` into the slot `out`, as the tag `tag` asks it.
fn to_slot(value: &Value, tag: Tag, out: &mut Slot) {
  *out = match (value, tag) {
    (Value::None, _) => none_slot(),
    (Value::Bool(value), raw::TAG_BOOL) => Slot {
      tag: raw::TAG_BOOL,
      u: SlotU {
        b: i32::from(*value),
      },
    },
    (Value::U32(value), raw::TAG_U32) => Slot {
      tag: raw::TAG_U32,
      u: SlotU { u32: *value },
    },
    (Value::U64(value), raw::TAG_U64) => Slot {
      tag: raw::TAG_U64,
      u: SlotU { u64: *value },
    },
    (Value::F64(value), raw::TAG_F64) => Slot {
      tag: raw::TAG_F64,
      u: SlotU { f64: *value },
    },
    (Value::Str(text), raw::TAG_STR) => {
      // The text of the test outlives the call, as the host of a page keeps
      // the bytes of an answer for it.
      Slot {
        tag: raw::TAG_STR,
        u: SlotU {
          str: Str {
            data: text.as_ptr().cast(),
            len: text.len(),
          },
        },
      }
    }
    (Value::Buf(_) | Value::Obj(_) | Value::Arr(_) | Value::Fn(_), raw::TAG_VALUE) => {
      value_slot(push(value.clone()))
    }
    _ => none_slot(),
  };
}

unsafe extern "C" fn obj_get(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  tag: Tag,
  out: *mut Slot,
) -> raw::Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  let Some(Value::Obj(map)) = value_of(obj) else {
    return raw::ERR_ARG;
  };
  if let Some(value) = map.get(&key) {
    to_slot(value, tag, out);
  }
  raw::OK
}

unsafe extern "C" fn obj_set(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  value: *const Slot,
) -> raw::Status {
  let value = slot_value(unsafe { &*value });
  let mut state = lock_state();
  let Some(Some(Value::Obj(map))) = state.value_li.get_mut(obj.saturating_sub(1)) else {
    return raw::ERR_ARG;
  };
  map.insert(key, value);
  raw::OK
}

unsafe extern "C" fn arr_new(_env: *mut Env, len: u32) -> raw::Value {
  push(Value::Arr(vec![
    None;
    usize::try_from(len).expect("a length")
  ]))
}

unsafe extern "C" fn arr_get(
  _env: *mut Env,
  arr: raw::Value,
  at: u32,
  tag: Tag,
  out: *mut Slot,
) -> raw::Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  let Some(Value::Arr(items)) = value_of(arr) else {
    return raw::ERR_ARG;
  };
  if let Some(Some(value)) = items.get(usize::try_from(at).expect("an index")) {
    to_slot(value, tag, out);
  }
  raw::OK
}

unsafe extern "C" fn arr_set(
  _env: *mut Env,
  arr: raw::Value,
  at: u32,
  value: *const Slot,
) -> raw::Status {
  let value = slot_value(unsafe { &*value });
  let mut state = lock_state();
  let Some(Some(Value::Arr(items))) = state.value_li.get_mut(arr.saturating_sub(1)) else {
    return raw::ERR_ARG;
  };
  let at = usize::try_from(at).expect("an index");
  if items.len() <= at {
    items.resize(at + 1, None);
  }
  items[at] = Some(value);
  raw::OK
}

unsafe extern "C" fn throw_error(
  _env: *mut Env,
  kind: raw::ErrKind,
  message: *const c_char,
  message_len: usize,
  _class_name: *const c_char,
  _class_name_len: usize,
  _code: i32,
  _has_code: i32,
) {
  let text = if message.is_null() || message_len == 0 {
    String::new()
  } else {
    let bytes = unsafe { from_raw_parts(message.cast::<u8>(), message_len) };
    String::from_utf8_lossy(bytes).into_owned()
  };
  lock_state().thrown = Some(Thrown {
    kind,
    message: text,
  });
}

// The handles: nothing of the sysinfo plugin keeps a value of the page across
// its calls, so the host of the tests answers what an empty table answers.

unsafe extern "C" fn own_new(
  _env: *mut Env,
  _type_id: *const c_void,
  _data: *mut c_void,
  _external_size: usize,
  _out: *mut Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn own_take(
  _env: *mut Env,
  _value: raw::Value,
  _type_id: *const c_void,
  _out: *mut *mut c_void,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn borrow(
  _env: *mut Env,
  _value: raw::Value,
  _type_id: *const c_void,
  _exclusive: i32,
  _out: *mut *mut c_void,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn attach(
  _env: *mut Env,
  _obj: raw::Value,
  _key: u32,
  _value: *const Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn attached(
  _env: *mut Env,
  _obj: raw::Value,
  _key: u32,
  out: *mut Slot,
) -> raw::Status {
  unsafe { *out = none_slot() };
  raw::OK
}

unsafe extern "C" fn keep(_env: *mut Env, _value: *const Slot) -> raw::Handle {
  0
}

unsafe extern "C" fn kept(_env: *mut Env, _handle: raw::Handle, out: *mut Slot) -> raw::Status {
  unsafe { *out = none_slot() };
  raw::OK
}

unsafe extern "C" fn drop_keep(_env: *mut Env, _handle: raw::Handle) {}

unsafe extern "C" fn weak_ref(_env: *mut Env, _value: *const Slot) -> raw::Handle {
  0
}

unsafe extern "C" fn weak_get(_env: *mut Env, _handle: raw::Handle, out: *mut Slot) -> raw::Status {
  unsafe { *out = none_slot() };
  raw::OK
}

unsafe extern "C" fn drop_weak(_env: *mut Env, _handle: raw::Handle) {}

unsafe extern "C" fn create_fn(
  _env: *mut Env,
  _desc: *const raw::ClosureDesc,
  _out: *mut Slot,
) -> raw::Status {
  raw::ERR_ARG
}

// The bytes (0305): the plugin allocates in the table of the tests and
// commits once. The copy path counts itself, and the test of the round
// expects it to stay still.

unsafe extern "C" fn buf_alloc(
  _env: *mut Env,
  len: usize,
  data: *mut *mut u8,
  token: *mut u64,
) -> raw::Status {
  let mut state = lock_state();
  state.next_token += 1;
  let mut bytes = vec![0u8; len];
  let at = bytes.as_mut_ptr();
  let id = state.next_token;
  state.pending_li.insert(id, bytes);
  unsafe {
    *data = at;
    *token = id;
  }
  raw::OK
}

unsafe extern "C" fn buf_commit(
  _env: *mut Env,
  token: u64,
  len: usize,
  out: *mut Slot,
) -> raw::Status {
  let mut state = lock_state();
  let bytes = match state.pending_li.remove(&token) {
    Some(bytes) if bytes.len() == len => bytes,
    Some(bytes) => {
      state.pending_li.insert(token, bytes);
      return raw::ERR_ARG;
    }
    None => return raw::ERR_ARG,
  };
  state.commit_calls += 1;
  state.buf_li.push(bytes);
  let at = state.buf_li.len() - 1;
  let word = {
    state.value_li.push(Some(Value::Buf(at)));
    state.value_li.len()
  };
  unsafe { *out = value_slot(word) };
  raw::OK
}

unsafe extern "C" fn buf_abort(_env: *mut Env, token: u64) {
  lock_state().pending_li.remove(&token);
}

unsafe extern "C" fn buf_new(
  _env: *mut Env,
  data: *const u8,
  len: usize,
  out: *mut Slot,
) -> raw::Status {
  let mut state = lock_state();
  let bytes = if data.is_null() || len == 0 {
    Vec::new()
  } else {
    unsafe { from_raw_parts(data, len) }.to_vec()
  };
  state.buf_new_calls += 1;
  state.buf_li.push(bytes);
  let at = state.buf_li.len() - 1;
  let word = {
    state.value_li.push(Some(Value::Buf(at)));
    state.value_li.len()
  };
  unsafe { *out = value_slot(word) };
  raw::OK
}

unsafe extern "C" fn buf_pin(
  _env: *mut Env,
  _value: raw::Value,
  _data: *mut *const u8,
  _len: *mut usize,
  _pin: *mut raw::BufPin,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn buf_unpin(_env: *mut Env, _pin: raw::BufPin) {}

/// The life of the bytes of the context of the tests, which a value of the
/// plugin holds a reference to.
struct Life {
  refs: AtomicUsize,
  alive: AtomicBool,
}

unsafe extern "C" fn buf_live(_env: *mut Env) -> *mut raw::BufLive {
  Box::into_raw(Box::new(Life {
    refs: AtomicUsize::new(1),
    alive: AtomicBool::new(true),
  }))
  .cast()
}

unsafe extern "C" fn buf_live_release(live: *mut raw::BufLive) {
  let life = unsafe { &*(live as *const Life) };
  // The last reference lets the block go.
  if life.refs.fetch_sub(1, Ordering::SeqCst) == 1 {
    drop(unsafe { Box::from_raw(live.cast::<Life>()) });
  }
}

unsafe extern "C" fn buf_live_alive(live: *const raw::BufLive) -> i32 {
  let life = unsafe { &*(live as *const Life) };
  i32::from(life.alive.load(Ordering::SeqCst))
}

unsafe extern "C" fn spawn_blocking(
  _env: *mut Env,
  _desc: *const raw::BlockingDesc,
) -> raw::Status {
  raw::ERR_ARG
}

// The callbacks and the channels (0308): the plugin pushes the rounds of a
// watch through one.

unsafe extern "C" fn value_call(
  env: *mut Env,
  fn_slot: *const Slot,
  _recv: *const Slot,
  arg_li: *const Slot,
  argc: u32,
  _ret_tag: Tag,
  ret: *mut Slot,
  _thrown_message: *mut Str,
) -> raw::Status {
  let word = unsafe {
    match (*fn_slot).tag {
      raw::TAG_FN | raw::TAG_VALUE => (*fn_slot).u.val,
      _ => return raw::ERR_ARG,
    }
  };
  let Some(Value::Fn(at)) = value_of(word) else {
    return raw::ERR_ARG;
  };
  let (call, data) = {
    let state = lock_state();
    match state.closure_li.get(at).and_then(Option::as_ref) {
      Some(closure) => (closure.call, closure.data),
      None => return raw::ERR_ARG,
    }
  };
  unsafe { call(env, data as *mut c_void, arg_li, argc, ret) }
}

unsafe extern "C" fn channel_new(
  _env: *mut Env,
  fn_slot: *const Slot,
  out_id: *mut u64,
) -> raw::Status {
  let word = unsafe {
    match (*fn_slot).tag {
      raw::TAG_FN | raw::TAG_VALUE => (*fn_slot).u.val,
      _ => return raw::ERR_ARG,
    }
  };
  if !matches!(value_of(word), Some(Value::Fn(_))) {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  state.next_channel_id += 1;
  let id = state.next_channel_id;
  state.channel_li.push(Channel {
    id,
    value: word,
    closed: false,
  });
  unsafe { *out_id = id };
  raw::OK
}

unsafe extern "C" fn channel_call(
  _id: u64,
  _desc: *const raw::ChannelDesc,
  _waker: raw::Waker,
) -> raw::Status {
  raw::ERR_STATE
}

unsafe extern "C" fn channel_emit(id: u64, desc: *const raw::ChannelDesc) -> raw::Status {
  if desc.is_null() {
    return raw::ERR_ARG;
  }
  let desc = unsafe { &*desc };
  let Some(run) = desc.run else {
    return raw::ERR_ARG;
  };
  let mut state = lock_state();
  // A host that refuses a push, as a context that is going away does: the
  // plugin has to hear of it and end its watch.
  if state.refuse_emits > 0 {
    state.refuse_emits -= 1;
    return raw::ERR_STATE;
  }
  if !state
    .channel_li
    .iter()
    .any(|channel| channel.id == id && !channel.closed)
  {
    return raw::ERR_CLOSED;
  }
  state.emit_li.push(Emit {
    id,
    data: desc.data as usize,
    run: Some(run),
    drop: desc.drop,
    done: false,
  });
  raw::OK
}

unsafe extern "C" fn channel_drop(id: u64) {
  let mut state = lock_state();
  state.drop_li.push(id);
  for channel in &mut state.channel_li {
    if channel.id == id {
      channel.closed = true;
    }
  }
  // A push that never ran loses the block of the plugin, once.
  for emit in &mut state.emit_li {
    if emit.id == id && !emit.done {
      emit.done = true;
      if let Some(drop) = emit.drop {
        unsafe { drop(emit.data as *mut c_void) };
      }
    }
  }
}

unsafe extern "C" fn add_method(
  _host: *const Host,
  _type_id: *const c_void,
  _desc: *const raw::FnDesc,
) -> raw::Status {
  raw::OK
}

/// The table of the host of the tests, installed once for the process. Every
/// group the ABI asks for is there; the calls the sysinfo plugin makes run,
/// and the ones it never makes answer what an empty table answers.
fn install() -> &'static Host {
  static HOST: OnceLock<&'static Host> = OnceLock::new();
  HOST.get_or_init(|| {
    let host = Host {
      abi_version: raw::ABI_VERSION,
      struct_size: size_of::<Host>() as u32,
      add_fn: Some(add_fn),
      add_obj: Some(add_obj),
      key_intern: Some(key_intern),
      obj_new: Some(obj_new),
      obj_get: Some(obj_get),
      obj_set: Some(obj_set),
      arr_new: Some(arr_new),
      arr_get: Some(arr_get),
      arr_set: Some(arr_set),
      throw_error: Some(throw_error),
      own_new: Some(own_new),
      own_take: Some(own_take),
      borrow: Some(borrow),
      attach: Some(attach),
      attached: Some(attached),
      keep: Some(keep),
      kept: Some(kept),
      drop_keep: Some(drop_keep),
      weak_ref: Some(weak_ref),
      weak_get: Some(weak_get),
      drop_weak: Some(drop_weak),
      create_fn: Some(create_fn),
      buf_alloc: Some(buf_alloc),
      buf_commit: Some(buf_commit),
      buf_abort: Some(buf_abort),
      buf_new: Some(buf_new),
      buf_pin: Some(buf_pin),
      buf_unpin: Some(buf_unpin),
      buf_live: Some(buf_live),
      buf_live_release: Some(buf_live_release),
      buf_live_alive: Some(buf_live_alive),
      spawn_blocking: Some(spawn_blocking),
      caller_get: None,
      window_cap: None,
      window_create: None,
      window_close: None,
      window_show: None,
      window_hide: None,
      window_bounds_get: None,
      window_bounds_set: None,
      window_move: None,
      window_drag: None,
      window_ignore_mouse: None,
      window_shape_set: None,
      window_on: None,
      window_off: None,
      ui_post: None,
      call_take: None,
      call_cancel: None,
      fast_env_of: None,
      value_call: Some(value_call),
      channel_new: Some(channel_new),
      channel_call: Some(channel_call),
      channel_emit: Some(channel_emit),
      channel_drop: Some(channel_drop),
      add_method: Some(add_method),
      window_title_get: None,
      window_title_set: None,
      window_focus: None,
      window_minimize: None,
      window_maximize: None,
      window_restore: None,
      window_set: None,
    };
    let host: &'static Host = Box::leak(Box::new(host));
    // SAFETY: the table lives for the process.
    unsafe { entry::set_host(host) };
    host
  })
}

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

/// The words the pushes of the watches carried, in the order they ran.
fn push_word_li() -> MutexGuard<'static, Vec<raw::Value>> {
  static WORD_LI: Mutex<Vec<raw::Value>> = Mutex::new(Vec::new());
  WORD_LI.lock().unwrap_or_else(|poison| poison.into_inner())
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

/// The callback of a watch of the tests: it names the value the push carried.
unsafe extern "C" fn on_push(
  _env: *mut Env,
  _data: *mut c_void,
  arg_li: *const Slot,
  argc: u32,
  _ret: *mut Slot,
) -> raw::Status {
  if argc == 0 {
    return raw::OK;
  }
  let slot = unsafe { &*arg_li };
  if slot.tag == raw::TAG_VALUE {
    push_word_li().push(unsafe { slot.u.val });
  }
  raw::OK
}

/// The function of the page that counts the pushes, as an argument of a call.
fn push_fn_slot() -> Slot {
  let mut state = lock_state();
  let at = state.closure_li.len();
  state.closure_li.push(Some(Closure {
    call: on_push,
    data: 0,
  }));
  state.value_li.push(Some(Value::Fn(at)));
  Slot {
    tag: raw::TAG_FN,
    u: SlotU {
      val: state.value_li.len(),
    },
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
  lock_state().buf_li[*at].clone()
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

/// Runs the pushes the channels carry, as the sequence of the page would: the
/// run, then the free of the block of the plugin.
fn run_channel_calls() {
  let emit_li: Vec<Emit> = {
    let mut state = lock_state();
    let mut out = Vec::new();
    for emit in &mut state.emit_li {
      if !emit.done {
        emit.done = true;
        out.push(*emit);
      }
    }
    out
  };
  for emit in emit_li {
    let word = {
      let state = lock_state();
      state
        .channel_li
        .iter()
        .find(|channel| channel.id == emit.id && !channel.closed)
        .map(|channel| channel.value)
    };
    if let (Some(word), Some(run)) = (word, emit.run) {
      unsafe { run(env(), word, emit.data as *mut c_void) };
    }
    if let Some(drop) = emit.drop {
      unsafe { drop(emit.data as *mut c_void) };
    }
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

  // One round answers to every read of the table: the orders of two columns
  // are two reads of the same rows.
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
  let pid_li_of =
    |table: &[(u32, String, u64)]| table.iter().map(|row| row.0).collect::<Vec<u32>>();
  assert_eq!(pid_li_of(&by_other), pid_li_of(&by_memory));

  // The filter carries: the rows whose name carries the text, without regard
  // to the case, and the rows whose pid carries the digits of it.
  let (pid, name, _) = &by_pid[0];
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
  // the filter of nothing.
  assert!(
    table_of(
      &api::__WEB0_FN_PROCESS_LI,
      &[str_slot("pid"), str_slot("no-such-process-4451")]
    )
    .is_empty()
  );
  assert_eq!(
    table_of(&api::__WEB0_FN_PROCESS_LI, &[str_slot("pid")]).len(),
    by_pid.len(),
  );
}

#[test]
fn the_watch_pushes_and_stops_at_unwatch() {
  let _serial = serial();

  // The watch pushes the shape of the getter `all`, off the thread of the
  // page, at the shortest interval the plugin takes.
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("all"), u64_slot(min_ms()), push_fn_slot()],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  assert!(id > 0);

  // The first push is due one period after the call; the first round of the
  // host may take the interval of the cpu out.
  let deadline = Instant::now() + Duration::from_secs(5);
  while push_word_li().is_empty() && Instant::now() < deadline {
    thread::sleep(Duration::from_millis(10));
    run_channel_calls();
  }
  assert!(!push_word_li().is_empty(), "a push arrived");

  // The push of `all` is the shape of the getter: the shares cross as
  // numbers, not as the bytes of a buffer, which stays on the thread of the
  // page.
  run_channel_calls();
  let word = *push_word_li().last().expect("a push");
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

  // Nothing is pushed after the stop, past the pushes that were on their way.
  thread::sleep(Duration::from_millis(400));
  run_channel_calls();
  let stopped = push_word_li().len();
  thread::sleep(Duration::from_millis(400));
  run_channel_calls();
  assert_eq!(push_word_li().len(), stopped, "no push after the stop");

  // A kind the plugin does not take is a TypeError, and a period under the
  // read interval of the cpu is out of range.
  let (status, _) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("bogus"), u64_slot(min_ms()), push_fn_slot()],
  );
  assert_eq!(status, raw::THROW);
  let thrown_out = thrown().expect("the kind threw");
  assert_eq!(thrown_out.kind, raw::ERR_KIND_TYPE);
  assert!(thrown_out.message.contains("all"));
  for ms in [0, min_ms() - 1] {
    let (status, _) = call(
      &api::__WEB0_FN_WATCH,
      &[str_slot("all"), u64_slot(ms), push_fn_slot()],
    );
    assert_eq!(status, raw::THROW, "{ms} ms was taken");
    let thrown_out = thrown().expect("the period threw");
    assert_eq!(thrown_out.kind, raw::ERR_KIND_RANGE, "{ms} ms");
  }
}

#[test]
fn the_getters_answer_while_a_watch_reads_the_host() {
  let _serial = serial();

  // A watch at the shortest period reads the host nearly all the time: every
  // read waits the interval of the cpu out, and the interval is the period.
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("all"), u64_slot(min_ms()), push_fn_slot()],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  let before = push_word_li().len();
  let deadline = Instant::now() + Duration::from_secs(5);
  while push_word_li().len() == before && Instant::now() < deadline {
    thread::sleep(Duration::from_millis(10));
    run_channel_calls();
  }
  assert!(push_word_li().len() > before, "a push arrived");

  // The getters of the round answer from the round alone, which the read of
  // the watch does not hold: a getter that waited on that read would take the
  // interval of the cpu per call, and the watch reads at that interval.
  let started = Instant::now();
  let mut call_count = 0u32;
  while started.elapsed() < Duration::from_millis(300) {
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

  // A watch of a long period sleeps at once, and the sleep is cut in slices
  // the stop is read between: the thread wakes, lets its channel go, and the
  // host sees the drop.
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("all"), u64_slot(60_000), push_fn_slot()],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  let channel = newest_channel_id();
  assert_eq!(channel_drop_count(channel), 0);
  let (status, ret) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(id)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(answered(&ret), Value::Bool(true));

  let deadline = Instant::now() + Duration::from_secs(2);
  while channel_drop_count(channel) == 0 && Instant::now() < deadline {
    thread::sleep(Duration::from_millis(10));
  }
  assert_eq!(
    channel_drop_count(channel),
    1,
    "the watch let its channel go"
  );
}

#[test]
fn the_watch_that_cannot_push_reports_the_error_and_stops() {
  let _serial = serial();

  // A push the host refuses ends the watch: the page hears of it through the
  // channel, in place of the round, and the id names no watch after that.
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("fan_li"), u64_slot(min_ms()), push_fn_slot()],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  let before = push_word_li().len();
  let deadline = Instant::now() + Duration::from_secs(5);
  while push_word_li().len() == before && Instant::now() < deadline {
    thread::sleep(Duration::from_millis(10));
    run_channel_calls();
  }
  assert!(push_word_li().len() > before, "a push arrived");

  // The host refuses the next push, and the one after it carries the error.
  lock_state().refuse_emits = 1;
  let deadline = Instant::now() + Duration::from_secs(5);
  while push_word_li().len() == before + 1 && Instant::now() < deadline {
    thread::sleep(Duration::from_millis(10));
    run_channel_calls();
  }
  assert!(push_word_li().len() > before + 1, "the error arrived");
  let word = *push_word_li().last().expect("the error push");
  let push = value_of(word).expect("the push of the page");
  match prop_of(&push, "error") {
    Some(Value::Str(error)) => assert!(!error.is_empty(), "the error names itself"),
    other => panic!("the push of the error is a text, got {other:?}"),
  }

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
  // its thread and its channel go instead of sleeping on.
  let (status, ret) = call(
    &api::__WEB0_FN_WATCH,
    &[str_slot("fan_li"), u64_slot(min_ms()), push_fn_slot()],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Value::U64(id) = answered(&ret) else {
    panic!("the watch answers its id");
  };
  let channel = newest_channel_id();
  let before = push_word_li().len();
  let deadline = Instant::now() + Duration::from_secs(5);
  while push_word_li().len() == before && Instant::now() < deadline {
    thread::sleep(Duration::from_millis(10));
    run_channel_calls();
  }
  assert!(push_word_li().len() > before, "a push arrived");
  // The page drops the channel: the push after this one fails.
  unsafe { channel_drop(channel) };

  // The watch lets its channel go once more, and takes its entry with it: what
  // is left of the id names no watch.
  let deadline = Instant::now() + Duration::from_secs(5);
  while channel_drop_count(channel) < 2 && Instant::now() < deadline {
    thread::sleep(Duration::from_millis(10));
  }
  assert!(channel_drop_count(channel) >= 2, "the watch closed its end");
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

  // The detail of a row of the table is the same process.
  let by_pid = table_of(&api::__WEB0_FN_PROCESS_LI, &[str_slot("pid")]);
  if let Some((pid, name, _)) = by_pid.first() {
    let (status, ret) = call(&api::__WEB0_FN_PROCESS_DETAIL, &[u32_slot(*pid)]);
    assert_eq!(status, raw::OK, "{:?}", thrown());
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
  }

  // A pid nothing runs under has no detail, and the answer of nothing is the
  // empty slot, which the page reads as undefined.
  let (status, ret) = call(&api::__WEB0_FN_PROCESS_DETAIL, &[u32_slot(u32::MAX)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_NONE);
}
