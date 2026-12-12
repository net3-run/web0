//! The host of the tests, shared by the crates that test their SDK bindings:
//! the `Host` table of the ABI, the values it keeps, the window operations,
//! the callbacks and the buffer life. One implementation, so a test crate
//! names the host instead of writing one.

use core::{
  ffi::{CStr, c_char, c_void},
  mem::size_of,
  ptr, slice, str,
};
#[allow(unused_imports)]
use std::{
  cell::{Cell, RefCell},
  collections::BTreeMap,
  mem::take,
  slice::from_raw_parts,
  sync::{
    Mutex, MutexGuard, OnceLock,
    atomic::{AtomicBool, AtomicUsize, Ordering},
    mpsc::channel,
  },
  thread::{JoinHandle, spawn},
};

use web0_plugin::{
  entry,
  raw::{self, Env, Host, Slot, SlotU, Str, Tag},
};

#[derive(Clone, Debug, PartialEq)]
pub enum Value {
  Bool(bool),
  I32(i32),
  U32(u32),
  I64(i64),
  U64(u64),
  F64(f64),
  Str(String),
  Obj(BTreeMap<u32, Value>),
  Arr(Vec<Option<Value>>),
  /// The wrapper object of the resource `at`.
  Res(usize),
  /// The JS function of the closure `at`.
  Fn(usize),
  /// The buffer `at` of the host.
  Buf(usize),
  None,
}

/// One buffer the host holds: the bytes and the checks the host makes of a
/// buffer to write.
pub struct HostBuf {
  pub bytes: Vec<u8>,
  pub shared: bool,
  pub detached: bool,
  pub immutable: bool,
  pub resizable: bool,
  /// The pins of the buffer: a buffer to write is refused while one lives.
  pub pins: usize,
}

/// One allocation of the host, waiting for a commit.
pub struct Allocation {
  pub used: bool,
  pub generation: u32,
  pub bytes: Vec<u8>,
}

/// The life of the bytes of the context, as the host of the tests keeps it: a
/// value of the plugin holds a reference, and the close marks it dead.
pub struct FakeLive {
  pub refs: AtomicUsize,
  pub alive: AtomicBool,
}

/// The value a promise settled with, copied out of the slot of the poll: the
/// record of the host is shared between its thread and the test thread, and a
/// slot names pointers of one of them.
#[derive(Clone, Copy)]
pub struct Settled {
  pub tag: Tag,
  pub bits: u64,
}

impl Settled {
  pub fn of(slot: &Slot) -> Self {
    let bits = match slot.tag {
      raw::TAG_BOOL => (unsafe { slot.u.b }) as u64,
      raw::TAG_I32 => (unsafe { slot.u.i32 }) as u64,
      raw::TAG_U32 => (unsafe { slot.u.u32 }) as u64,
      raw::TAG_I64 => (unsafe { slot.u.i64 }) as u64,
      raw::TAG_U64 => unsafe { slot.u.u64 },
      raw::TAG_F64 => unsafe { slot.u.f64 }.to_bits(),
      _ => 0,
    };
    Self {
      tag: slot.tag,
      bits,
    }
  }

  pub fn u32(self) -> u32 {
    self.bits as u32
  }

  pub fn u64(self) -> u64 {
    self.bits
  }
}

/// The promise of one async function of the plugin (0306).
#[derive(Clone)]
pub enum Promise {
  Pending,
  Resolved(Settled),
  Rejected(Thrown),
}

/// One future the host still polls: the head the plugin handed over, its waker
/// id, and the promise the host made of it. The head is kept as an address,
/// with the two calls the host runs of it.
pub struct FakeFuture {
  pub id: u64,
  pub poll: Option<raw::FuturePoll>,
  pub drop: Option<raw::DropFn>,
  pub data: usize,
  pub promise: Promise,
  // The host dropped the future: the record keeps the promise of the test.
  pub finished: bool,
}

/// One resource the host holds for a wrapper object.
pub struct Held {
  pub type_id: usize,
  // The box the plugin gave over, as an address.
  pub ptr: usize,
  pub bytes: usize,
  pub drop: Option<raw::DropFn>,
  // The box went back to the plugin, or the value was dropped.
  pub taken: bool,
  pub shared: i32,
  pub exclusive: bool,
  pub dropped: usize,
}

/// One value of the handle table of the context.
pub struct Kept {
  pub generation: u32,
  pub weak: bool,
  pub value: Option<Value>,
  pub used: bool,
}

/// A resource type the plugin registered.
#[derive(Clone)]
pub struct TypeEntry {
  pub type_id: usize,
  pub name: String,
  pub drop: Option<raw::DropFn>,
}

impl State {
  /// The drop of a type, where the plugin registered it.
  pub fn kind_of(&self, type_id: usize) -> Option<Option<raw::DropFn>> {
    self
      .obj_li
      .iter()
      .find(|entry| entry.type_id == type_id)
      .map(|entry| entry.drop)
  }
}

/// One closure of the context, and its JS function.
pub struct Closure {
  // What the closure holds, as an address.
  pub data: usize,
  pub call: raw::ClosureCall,
  pub drop: Option<raw::DropFn>,
  pub dropped: usize,
}

/// A method of a resource type the plugin registered (0308).
#[derive(Clone)]
pub struct MethodEntry {
  pub type_id: usize,
  pub name: String,
  pub arg_tag_li: Vec<Tag>,
  pub ret_tag: Tag,
  pub entry: raw::Entry,
}

/// A function of the page the host kept for a channel (0308).
pub struct FakeChannel {
  pub id: u64,
  /// The word of the closure the function names.
  pub value: raw::Value,
  pub closed: bool,
}

/// One call of a channel the host has not run yet, and the descriptor of the
/// plugin it took. The descriptor is kept as the fields the host reads, so the
/// state of the tests stays `Send`.
pub struct FakeChannelCall {
  pub id: u64,
  pub data: usize,
  pub run: Option<raw::ChannelRun>,
  pub drop: Option<raw::DropFn>,
  pub waker: raw::Waker,
  // The call ran, or a drop of the channel dropped its descriptor.
  pub done: bool,
}

/// What a call threw, as the host of the tests keeps it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Thrown {
  pub kind: raw::ErrKind,
  pub message: String,
  pub class: String,
  pub code: Option<i32>,
}

/// The state of the host: the values it made, the keys it interned, the bytes
/// it keeps for the slots of the call, what the last call threw, and the handles
/// of 0304.
#[derive(Default)]
pub struct State {
  pub value_li: Vec<Option<Value>>,
  pub key_li: Vec<String>,
  pub retain_li: Vec<Box<str>>,
  pub thrown: Option<Thrown>,
  pub registered: Vec<String>,
  // The resource types the plugin registered, in order.
  pub obj_li: Vec<TypeEntry>,
  // The resources the host holds, by slot.
  pub res_li: Vec<Held>,
  // The private slots of the objects: (object, key) -> value.
  pub private_li: BTreeMap<((u8, usize), u32), Value>,
  // The values the plugin keeps, by slot.
  pub handle_li: Vec<Kept>,
  pub free_li: Vec<usize>,
  // The borrows of the call under way: the slot and whether it is exclusive.
  pub borrow_li: Vec<(usize, bool)>,
  // The closures of the context.
  pub closure_li: Vec<Option<Closure>>,
  // The bytes of the resources in the accounting of V8.
  pub accounted: usize,
  // Whether V8 collected the values of the weak handles.
  pub collected: bool,
  // The buffers of the context, the allocations waiting for a commit, and the
  // pins of the values of JS (0305).
  pub buf_li: Vec<HostBuf>,
  pub pending_li: Vec<Allocation>,
  pub pin_li: Vec<Option<usize>>,
  // The commits, the aborts and the unpins the host made, and the switch that
  // refuses a commit for the test of a value that stays with the plugin.
  pub commit_calls: usize,
  pub abort_calls: usize,
  pub unpin_calls: usize,
  pub buf_new_calls: usize,
  pub refuse_commit: bool,
  // The allocation the test refuses, and the life of the bytes of the context.
  pub refuse_alloc: bool,
  pub refuse_spawn: bool,
  pub live: Option<usize>,
  // The futures the host polls (0306), the waker ids they were woken with, and
  // the work of the pool it started.
  pub future_li: Vec<Option<FakeFuture>>,
  pub next_future_id: u64,
  pub wake_li: Vec<u64>,
  pub future_polls: usize,
  pub future_drops: usize,
  pub spawn_calls: usize,
  pub thread_li: Vec<JoinHandle<()>>,
  // The window group (1302): the calls the UI thread completes, the tasks it
  // runs, and the subscriptions of the context.
  pub call_li: Vec<Option<FakeCall>>,
  pub next_call_id: u64,
  pub ui_li: Vec<FakeUi>,
  pub sub_li: Vec<Option<FakeSub>>,
  pub next_sub_id: u64,
  // What the window operations did, and the answer the next one refuses with.
  pub op_li: Vec<String>,
  pub next_error: Option<raw::Status>,
  pub cap_bits: u32,
  // The text of the title bar the text operations wrote, and what `window_set`
  // was given (1303).
  pub title: String,
  pub set_bounds: (i32, i32, i32, i32),
  pub set_shape: (u32, u32),
  // What the last `window_create` ask named (1303).
  pub create_mode: raw::Mode,
  pub create_show: i32,
  pub create_center: i32,
  pub create_parent: i64,
  // The callbacks and the channels (0308): the methods of the resource types,
  // the functions of the page and the channels of the context.
  pub method_li: Vec<MethodEntry>,
  pub channel_li: Vec<FakeChannel>,
  pub channel_call_li: Vec<FakeChannelCall>,
  /// The channels the plugin let go, in the order it let them go.
  pub drop_li: Vec<u64>,
  /// The pushes the host refuses before it takes one again.
  pub refuse_emits: usize,
  pub next_channel_id: u64,
  // What the last value call did: the receiver and the count of the calls.
  pub last_this: Option<Value>,
  pub value_calls: usize,
  // A plugin entry a value call runs in place of the closure, with the word of
  // its receiver: the reentry of a callback into the plugin (0308).
  pub value_call_override: Option<(raw::Entry, raw::Value)>,
  // The descriptors of the channels the host dropped, exactly once each.
  pub desc_drops: usize,
  // The switch of a host that refuses a channel call without taking it.
  pub refuse_channel_call: bool,
  // The kind of the caller the host fills, `CALLER_PAGE` unless a test names
  // another one.
  pub caller_kind: raw::CallerKind,
}

pub fn state() -> &'static Mutex<State> {
  static STATE: OnceLock<Mutex<State>> = OnceLock::new();
  STATE.get_or_init(|| {
    Mutex::new(State {
      caller_kind: raw::CALLER_PAGE,
      ..State::default()
    })
  })
}

/// The state of the host. A test that fails inside the lock poisons it, and the
/// tests of one process go on with what is there: the state of the host is the
/// one of the process, not of a test.
pub fn lock_state() -> MutexGuard<'static, State> {
  state().lock().unwrap_or_else(|poison| poison.into_inner())
}

/// A test of the file runs alone: the state of the host is one for the process.
pub fn serial() -> MutexGuard<'static, ()> {
  static TEST: Mutex<()> = Mutex::new(());
  TEST.lock().unwrap_or_else(|poison| poison.into_inner())
}

pub fn value_of(word: raw::Value) -> Option<Value> {
  let state = lock_state();
  let at = word.checked_sub(1)?;
  state.value_li.get(at).cloned().flatten()
}

pub fn push(value: Value) -> raw::Value {
  let mut state = lock_state();
  state.value_li.push(Some(value));
  state.value_li.len()
}

// The host calls, in the order of the table of the ABI.

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn add_fn(_host: *const Host, desc: *const raw::FnDesc) -> raw::Status {
  let name = unsafe { CStr::from_ptr((*desc).name) };
  lock_state()
    .registered
    .push(name.to_string_lossy().into_owned());
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn add_obj(_host: *const Host, desc: *const raw::ObjDesc) -> raw::Status {
  let desc = unsafe { &*desc };
  let name = unsafe { CStr::from_ptr(desc.type_name) };
  let mut locked = lock_state();
  if locked.kind_of(desc.type_id as usize).is_some() {
    return raw::ERR_ARG;
  }
  locked.obj_li.push(TypeEntry {
    type_id: desc.type_id as usize,
    name: name.to_string_lossy().into_owned(),
    drop: desc.drop,
  });
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn key_intern(_env: *mut Env, key: *const c_char, len: usize) -> u32 {
  let bytes = unsafe { slice::from_raw_parts(key.cast::<u8>(), len) };
  let text = String::from_utf8_lossy(bytes).into_owned();
  let mut state = lock_state();
  if let Some(at) = state.key_li.iter().position(|key| *key == text) {
    return u32::try_from(at).expect("a short table") + 1;
  }
  state.key_li.push(text);
  u32::try_from(state.key_li.len()).expect("a short table")
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn obj_new(_env: *mut Env) -> raw::Value {
  push(Value::Obj(BTreeMap::new()))
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn obj_get(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  tag: Tag,
  out: *mut Slot,
) -> raw::Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  let Some(value) = value_of(obj) else {
    return raw::ERR_ARG;
  };
  let key_text = {
    let state = lock_state();
    state
      .key_li
      .get(usize::try_from(key).expect("a key").saturating_sub(1))
      .cloned()
  };
  match value {
    // An array owns `length` and its elements; the named properties are none
    // of the fake host's business.
    Value::Arr(items) => {
      if key_text.as_deref() == Some("length") {
        let len = u32::try_from(items.len()).expect("a short array");
        to_slot(&Value::U32(len), raw::TAG_U32, out);
      }
      raw::OK
    }
    Value::Obj(map) => {
      let Some(value) = map.get(&key) else {
        return raw::OK;
      };
      to_slot(value, tag, out);
      raw::OK
    }
    _ => raw::ERR_ARG,
  }
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn obj_set(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  value: *const Slot,
) -> raw::Status {
  let value = from_slot(unsafe { &*value });
  let mut state = lock_state();
  let Some(Some(Value::Obj(map))) = state.value_li.get_mut(obj.saturating_sub(1)) else {
    return raw::ERR_ARG;
  };
  map.insert(key, value);
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn arr_new(_env: *mut Env, len: u32) -> raw::Value {
  push(Value::Arr(vec![
    None;
    usize::try_from(len).expect("a length")
  ]))
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn arr_get(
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
  let Some(Some(value)) = items.get(usize::try_from(at).expect("an index")) else {
    return raw::OK;
  };
  to_slot(value, tag, out);
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn arr_set(
  _env: *mut Env,
  arr: raw::Value,
  at: u32,
  value: *const Slot,
) -> raw::Status {
  let value = from_slot(unsafe { &*value });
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

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn throw_error(
  _env: *mut Env,
  kind: raw::ErrKind,
  message: *const c_char,
  message_len: usize,
  class_name: *const c_char,
  class_name_len: usize,
  code: i32,
  has_code: i32,
) {
  let text = |ptr: *const c_char, len: usize| {
    if ptr.is_null() {
      return String::new();
    }
    let bytes = unsafe { slice::from_raw_parts(ptr.cast::<u8>(), len) };
    String::from_utf8_lossy(bytes).into_owned()
  };
  let thrown = Thrown {
    kind,
    message: text(message, message_len),
    class: text(class_name, class_name_len),
    code: (has_code != 0).then_some(code),
  };
  lock_state().thrown = Some(thrown);
}

/// The bytes a handle names: the generation above the slot of the table.
const fn handle_of(at: usize, generation: u32) -> raw::Handle {
  ((generation as u64) << 32) | (at as u64 + 1)
}

/// The slot of a handle, and its generation.
pub fn slot_of(handle: raw::Handle) -> Option<(usize, u32)> {
  let low = (handle as usize) & 0xffff_ffff;
  if low == 0 {
    return None;
  }
  Some((low - 1, (handle >> 32) as u32))
}

/// The identity of the object a private slot belongs to: the wrapper of a resource
/// is one object however many words of the table name it, and any other value of
/// the fake host is its word.
pub fn obj_key(word: raw::Value) -> (u8, usize) {
  match value_of(word) {
    Some(Value::Res(at)) => (1, at),
    Some(Value::Fn(at)) => (2, at),
    _ => (0, word),
  }
}

/// The type of a wrapper, where it is a resource of the type.
pub fn held_of(value: raw::Value, type_id: *const c_void) -> Option<usize> {
  let Some(Value::Res(at)) = value_of(value) else {
    return None;
  };
  let locked = lock_state();
  let held = locked.res_li.get(at)?;
  (held.type_id == type_id as usize).then_some(at)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn own_new(
  _env: *mut Env,
  type_id: *const c_void,
  data: *mut c_void,
  external_size: usize,
  out: *mut Slot,
) -> raw::Status {
  // The bytes of a value are the word of the plugin: past what a resource may
  // report, the host refuses it.
  if external_size > raw::MAX_EXTERNAL_BYTES {
    return raw::ERR_ARG;
  }
  let mut locked = lock_state();
  let Some(kind) = locked.kind_of(type_id as usize) else {
    return raw::ERR_ARG;
  };
  let at = locked.res_li.len();
  locked.res_li.push(Held {
    type_id: type_id as usize,
    ptr: data as usize,
    bytes: external_size,
    drop: kind,
    taken: false,
    shared: 0,
    exclusive: false,
    dropped: 0,
  });
  locked.accounted += external_size;
  locked.value_li.push(Some(Value::Res(at)));
  let word = locked.value_li.len();
  unsafe { *out = value_slot(word) };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn own_take(
  _env: *mut Env,
  value: raw::Value,
  type_id: *const c_void,
  out: *mut *mut c_void,
) -> raw::Status {
  let Some(at) = held_of(value, type_id) else {
    return raw::ERR_ARG;
  };
  let mut locked = lock_state();
  let held = &mut locked.res_li[at];
  if held.taken {
    return raw::ERR_CLOSED;
  }
  if held.exclusive || held.shared != 0 {
    return raw::ERR_BORROW;
  }
  held.taken = true;
  let bytes = held.bytes;
  let ptr = held.ptr;
  locked.accounted -= bytes;
  unsafe { *out = ptr as *mut c_void };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn borrow(
  _env: *mut Env,
  value: raw::Value,
  type_id: *const c_void,
  exclusive: i32,
  out: *mut *mut c_void,
) -> raw::Status {
  let Some(at) = held_of(value, type_id) else {
    return raw::ERR_ARG;
  };
  let mut locked = lock_state();
  let held = &mut locked.res_li[at];
  if held.taken {
    return raw::ERR_CLOSED;
  }
  if exclusive != 0 {
    if held.exclusive || held.shared != 0 {
      return raw::ERR_BORROW;
    }
    held.exclusive = true;
  } else {
    if held.exclusive {
      return raw::ERR_BORROW;
    }
    held.shared += 1;
  }
  let ptr = held.ptr;
  locked.borrow_li.push((at, exclusive != 0));
  unsafe { *out = ptr as *mut c_void };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn attach(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  value: *const Slot,
) -> raw::Status {
  let value = from_slot(unsafe { &*value });
  // The identity of the object before the lock: the key of a wrapper reads the
  // table of the values.
  let object = obj_key(obj);
  lock_state().private_li.insert((object, key), value);
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn attached(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  out: *mut Slot,
) -> raw::Status {
  let object = obj_key(obj);
  let value = lock_state().private_li.get(&(object, key)).cloned();
  let slot = match value {
    Some(value) => {
      let word = push(value);
      value_slot(word)
    }
    None => none_slot(),
  };
  unsafe { *out = slot };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn keep(_env: *mut Env, value: *const Slot) -> raw::Handle {
  let value = from_slot(unsafe { &*value });
  keep_value(value, false)
}

/// One slot of the handle table of the context.
pub fn keep_value(value: Value, weak: bool) -> raw::Handle {
  let mut locked = lock_state();
  let at = if let Some(at) = locked.free_li.pop() {
    let entry = &mut locked.handle_li[at];
    entry.generation = entry.generation % u32::MAX + 1;
    at
  } else {
    locked.handle_li.push(Kept {
      generation: 1,
      weak,
      value: None,
      used: false,
    });
    locked.handle_li.len() - 1
  };
  let entry = &mut locked.handle_li[at];
  entry.used = true;
  entry.weak = weak;
  entry.value = Some(value);
  handle_of(at, entry.generation)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn kept(_env: *mut Env, handle: raw::Handle, out: *mut Slot) -> raw::Status {
  kept_at(handle, false, out)
}

fn kept_at(handle: raw::Handle, weak: bool, out: *mut Slot) -> raw::Status {
  let Some((at, generation)) = slot_of(handle) else {
    return raw::ERR_CLOSED;
  };
  let value = {
    let locked = lock_state();
    let Some(entry) = locked.handle_li.get(at) else {
      return raw::ERR_CLOSED;
    };
    if !entry.used || entry.weak != weak || entry.generation != generation {
      return raw::ERR_CLOSED;
    }
    if weak && locked.collected {
      None
    } else {
      let Some(value) = entry.value.clone() else {
        return raw::ERR_CLOSED;
      };
      Some(value)
    }
  };
  let slot = match value {
    Some(value) => value_slot(push(value)),
    None => none_slot(),
  };
  unsafe { *out = slot };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn drop_keep(_env: *mut Env, handle: raw::Handle) {
  drop_at(handle, false);
}

/// Lets a handle go, once: the generation of the slot moves on, so a handle no
/// plugin holds is closed.
pub fn drop_at(handle: raw::Handle, weak: bool) {
  let Some((at, generation)) = slot_of(handle) else {
    return;
  };
  {
    let mut locked = lock_state();
    let Some(entry) = locked.handle_li.get_mut(at) else {
      return;
    };
    if !entry.used || entry.weak != weak || entry.generation != generation {
      return;
    }
    entry.used = false;
    entry.value = None;
    entry.generation = entry.generation % u32::MAX + 1;
  }
  lock_state().free_li.push(at);
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn weak_ref(_env: *mut Env, value: *const Slot) -> raw::Handle {
  let value = from_slot(unsafe { &*value });
  keep_value(value, true)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn weak_get(
  _env: *mut Env,
  handle: raw::Handle,
  out: *mut Slot,
) -> raw::Status {
  kept_at(handle, true, out)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn drop_weak(_env: *mut Env, handle: raw::Handle) {
  drop_at(handle, true);
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn create_fn(
  _env: *mut Env,
  desc: *const raw::ClosureDesc,
  out: *mut Slot,
) -> raw::Status {
  let desc = unsafe { &*desc };
  let Some(call) = desc.call else {
    return raw::ERR_ARG;
  };
  let mut locked = lock_state();
  let at = locked.closure_li.len();
  locked.closure_li.push(Some(Closure {
    data: desc.data as usize,
    call,
    drop: desc.drop,
    dropped: 0,
  }));
  locked.value_li.push(Some(Value::Fn(at)));
  let word = locked.value_li.len();
  unsafe { *out = value_slot(word) };
  raw::OK
}

/// The text the host records as the exception of a call of a function of the
/// page.
pub fn throw_in_call(kind: raw::ErrKind, message: &str) -> raw::Status {
  lock_state().thrown = Some(Thrown {
    kind,
    message: message.to_owned(),
    class: String::new(),
    code: None,
  });
  raw::THROW
}

/// The text of the exception the host recorded, where the plugin asked for it:
/// the bytes stay with the slot table for the call.
unsafe fn fill_thrown_message(thrown_message: *mut Str) {
  if thrown_message.is_null() {
    return;
  }
  let message = lock_state()
    .thrown
    .as_ref()
    .map(|thrown| thrown.message.clone())
    .unwrap_or_default();
  let text: Box<str> = message.into();
  let (data, len) = (text.as_ptr().cast::<c_char>(), text.len());
  lock_state().retain_li.push(text);
  unsafe {
    *thrown_message = Str { data, len };
  }
}

/// The value a slot of a call of the fake host names.
pub fn slot_value(slot: &Slot) -> Option<Value> {
  match slot.tag {
    raw::TAG_NONE => Some(Value::None),
    raw::TAG_VALUE | raw::TAG_FN => value_of(unsafe { slot.u.val }),
    _ => Some(from_slot(slot)),
  }
}

/// Calls a function of the page the fake host keeps: the closure of a
/// `Value::Fn`, entered with the slots of the call.
/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn value_call(
  env: *mut Env,
  fn_slot: *const Slot,
  recv: *const Slot,
  arg_li: *const Slot,
  argc: u32,
  ret_tag: Tag,
  ret: *mut Slot,
  thrown_message: *mut Str,
) -> raw::Status {
  if fn_slot.is_null() || ret.is_null() || (argc != 0 && arg_li.is_null()) {
    return raw::ERR_ARG;
  }
  if !recv.is_null() {
    let receiver = unsafe { slot_value(&*recv) }.unwrap_or(Value::None);
    lock_state().last_this = Some(receiver);
  }
  let word = unsafe {
    match (*fn_slot).tag {
      raw::TAG_FN | raw::TAG_VALUE => (*fn_slot).u.val,
      _ => return raw::ERR_ARG,
    }
  };
  // The arguments cross as values of the call, as an argument of another type
  // does.
  let mut slot_li = Vec::with_capacity(usize::try_from(argc).unwrap_or(0));
  for at in 0..argc {
    let slot = unsafe { &*arg_li.add(usize::try_from(at).expect("an argument")) };
    let value = slot_value(slot).unwrap_or(Value::None);
    slot_li.push(value_slot(push(value)));
  }
  let Some(Value::Fn(at)) = value_of(word) else {
    return throw_in_call(raw::ERR_KIND_TYPE, "wants function, got value");
  };
  let (call, data) = {
    let locked = lock_state();
    match locked.closure_li.get(at).and_then(Option::as_ref) {
      Some(closure) => (closure.call, closure.data),
      None => return throw_in_call(raw::ERR_KIND_TYPE, "the function is closed"),
    }
  };
  // The callback of a test that calls the plugin again, with the receiver of
  // the outer call: the borrows of the call under way are still held.
  let mut state = lock_state();
  state.value_calls += 1;
  let override_target = state.value_call_override;
  drop(state);
  if let Some((entry, receiver)) = override_target {
    let mut nested_li = vec![res_slot(receiver)];
    nested_li.extend(slot_li.iter().copied());
    let mut nested_ret = none_slot();
    let nested_argc = u32::try_from(nested_li.len()).expect("a short list");
    // SAFETY: the slots are of this call, and the entry is the one of the
    // plugin.
    let status = unsafe { entry(env, nested_li.as_ptr(), nested_argc, &mut nested_ret) };
    if status != raw::OK {
      unsafe { fill_thrown_message(thrown_message) };
      return status;
    }
    let value = from_slot(&nested_ret);
    let mut out = none_slot();
    to_slot(&value, ret_tag, &mut out);
    unsafe { *ret = out };
    return raw::OK;
  }
  let mut closure_ret = none_slot();
  let status = unsafe {
    call(
      env,
      data as *mut c_void,
      slot_li.as_ptr(),
      argc,
      &mut closure_ret,
    )
  };
  if status != raw::OK {
    unsafe { fill_thrown_message(thrown_message) };
    return status;
  }
  // The answer of the closure goes back as the tag the plugin asked for. An
  // undefined answer leaves the slot empty and answers OK, as the host of a
  // page does: the plugin's type decides whether nothing is a value.
  let value = from_slot(&closure_ret);
  let mut out = none_slot();
  to_slot(&value, ret_tag, &mut out);
  unsafe { *ret = out };
  raw::OK
}

/// The entry a value call of the tests runs in place of the closure, and the
/// receiver it gets: a callback that calls the plugin again while a borrow of
/// the plugin is alive.
pub fn set_value_call_override(entry: raw::Entry, receiver: raw::Value) {
  load_state_mut().value_call_override = Some((entry, receiver));
}

/// Clears the override of the value calls.
pub fn clear_value_call_override() {
  load_state_mut().value_call_override = None;
}

/// The state of the host, for a write that needs no other field.
pub fn load_state_mut() -> MutexGuard<'static, State> {
  lock_state()
}

/// The channel a function of the page is kept by, where the context holds one.
pub fn channel_of(state: &State, id: u64) -> Option<usize> {
  state.channel_li.iter().position(|channel| channel.id == id)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn channel_new(
  _env: *mut Env,
  fn_slot: *const Slot,
  out_id: *mut u64,
) -> raw::Status {
  if fn_slot.is_null() || out_id.is_null() {
    return raw::ERR_ARG;
  }
  let slot = unsafe { &*fn_slot };
  let word = match slot.tag {
    raw::TAG_FN | raw::TAG_VALUE => unsafe { slot.u.val },
    _ => return raw::ERR_ARG,
  };
  if !matches!(value_of(word), Some(Value::Fn(_))) {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  state.next_channel_id += 1;
  let id = state.next_channel_id;
  state.channel_li.push(FakeChannel {
    id,
    value: word,
    closed: false,
  });
  unsafe { *out_id = id };
  raw::OK
}

/// Takes one call of a channel the way the sequence of the context would.
fn post_channel(id: u64, desc: *const raw::ChannelDesc, waker: raw::Waker) -> raw::Status {
  if desc.is_null() {
    return raw::ERR_ARG;
  }
  let desc = unsafe { *desc };
  if desc.run.is_none() || desc.drop.is_none() {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  // The switch of the test: a host that refuses the call and takes no
  // descriptor.
  if state.refuse_channel_call {
    return raw::ERR_STATE;
  }
  match channel_of(&state, id) {
    Some(at) if !state.channel_li[at].closed => {}
    _ => return raw::ERR_CLOSED,
  }
  state.channel_call_li.push(FakeChannelCall {
    id,
    data: desc.data as usize,
    run: desc.run,
    drop: desc.drop,
    waker,
    done: false,
  });
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn channel_call(
  id: u64,
  desc: *const raw::ChannelDesc,
  waker: raw::Waker,
) -> raw::Status {
  post_channel(id, desc, waker)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn channel_emit(id: u64, desc: *const raw::ChannelDesc) -> raw::Status {
  {
    let mut state = lock_state();
    // The switch of a test: a host that refuses a push, as a context that is
    // going away does.
    if state.refuse_emits > 0 {
      state.refuse_emits -= 1;
      return raw::ERR_STATE;
    }
  }
  post_channel(id, desc, raw::Waker { ctx: 0, wake: None })
}

/// Closes the channel `id`, as the close of a context does: the calls that
/// wait drop their descriptors once, and no push lands after it.
///
/// # Safety
/// `id` is a word the host handed out, and no caller holds the lock.
pub unsafe extern "C" fn channel_drop(id: u64) {
  let mut to_drop = Vec::new();
  {
    let mut state = lock_state();
    state.drop_li.push(id);
    for channel in &mut state.channel_li {
      if channel.id == id {
        channel.closed = true;
      }
    }
    for call in &mut state.channel_call_li {
      if call.id == id && !call.done {
        call.done = true;
        to_drop.push((call.data, call.drop));
      }
    }
  }
  // The descriptor of a call that did not run drops once, outside the lock.
  for (data, drop) in to_drop {
    if let Some(drop) = drop {
      unsafe { drop(data as *mut c_void) };
    }
    lock_state().desc_drops += 1;
  }
}

/// The calls of the channels of the tests the host has not run yet.
pub fn channel_call_count() -> usize {
  lock_state()
    .channel_call_li
    .iter()
    .filter(|call| !call.done)
    .count()
}

/// Runs the calls of the channels the way the sequence of the context would:
/// the run, the drop of the descriptor, then the wake.
pub fn run_channel_calls() {
  let calls: Vec<FakeChannelCall> = {
    let mut state = lock_state();
    let mut calls = Vec::new();
    for call in &mut state.channel_call_li {
      if !call.done {
        call.done = true;
        calls.push(FakeChannelCall {
          id: call.id,
          data: call.data,
          run: call.run,
          drop: call.drop,
          waker: call.waker,
          done: false,
        });
      }
    }
    calls
  };
  for call in calls {
    let value = {
      let state = lock_state();
      state
        .channel_li
        .iter()
        .find(|channel| channel.id == call.id && !channel.closed)
        .map(|channel| channel.value)
    };
    if let (Some(value), Some(run)) = (value, call.run) {
      unsafe { run(env(), value, call.data as *mut c_void) };
    }
    if let Some(drop) = call.drop {
      unsafe { drop(call.data as *mut c_void) };
    }
    lock_state().desc_drops += 1;
    if let Some(wake) = call.waker.wake {
      unsafe { wake(call.waker.ctx) };
    }
  }
}

/// The descriptors of the channels the host dropped, the run or a cancel.
pub fn desc_drops() -> usize {
  lock_state().desc_drops
}

/// Closes every channel of the fake context, as the close of a context does.
pub fn close_channels() {
  let id_li: Vec<u64> = lock_state()
    .channel_li
    .iter()
    .filter(|channel| !channel.closed)
    .map(|channel| channel.id)
    .collect();
  for id in id_li {
    unsafe { channel_drop(id) };
  }
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn add_method(
  _host: *const Host,
  type_id: *const c_void,
  desc: *const raw::FnDesc,
) -> raw::Status {
  let desc = unsafe { &*desc };
  let mut state = lock_state();
  if state.kind_of(type_id as usize).is_none() {
    return raw::ERR_ARG;
  }
  let name = unsafe { CStr::from_ptr(desc.name) }
    .to_string_lossy()
    .into_owned();
  if state
    .method_li
    .iter()
    .any(|method| method.type_id == type_id as usize && method.name == name)
  {
    return raw::ERR_ARG;
  }
  let Some(entry) = desc.entry else {
    return raw::ERR_ARG;
  };
  let arg_tag_li = (0..desc.argc)
    .map(|at| unsafe {
      *desc
        .arg_tag_li
        .add(usize::try_from(at).expect("an argument"))
    })
    .collect();
  state.method_li.push(MethodEntry {
    type_id: type_id as usize,
    name,
    arg_tag_li,
    ret_tag: desc.ret_tag,
    entry,
  });
  raw::OK
}

/// The token of an allocation: the generation above the slot of the table.
const fn alloc_token(at: usize, generation: u32) -> u64 {
  ((generation as u64) << 32) | (at as u64 + 1)
}

/// The slot of an allocation token, and its generation.
pub fn alloc_of(token: u64) -> Option<(usize, u32)> {
  let low = (token as usize) & 0xffff_ffff;
  if low == 0 {
    return None;
  }
  Some((low - 1, (token >> 32) as u32))
}

/// The bytes of a buffer of the table, null for an empty one.
pub fn buf_bytes(buf: &HostBuf) -> (*const u8, usize) {
  if buf.bytes.is_empty() {
    (ptr::null(), 0)
  } else {
    (buf.bytes.as_ptr(), buf.bytes.len())
  }
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn buf_alloc(
  _env: *mut Env,
  len: usize,
  data: *mut *mut u8,
  token: *mut u64,
) -> raw::Status {
  if data.is_null() || token.is_null() {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  // The switch of the test: an allocation the host refuses.
  if state.refuse_alloc {
    return raw::ERR_ARG;
  }
  let at = match state.pending_li.iter().position(|entry| !entry.used) {
    Some(at) => at,
    None => {
      state.pending_li.push(Allocation {
        used: false,
        generation: 1,
        bytes: Vec::new(),
      });
      state.pending_li.len() - 1
    }
  };
  let entry = &mut state.pending_li[at];
  entry.used = true;
  entry.bytes = vec![0u8; len];
  let first = if entry.bytes.is_empty() {
    ptr::null_mut()
  } else {
    entry.bytes.as_mut_ptr()
  };
  let id = alloc_token(at, entry.generation);
  unsafe {
    *data = first;
    *token = id;
  }
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn buf_commit(
  _env: *mut Env,
  token: u64,
  len: usize,
  out: *mut Slot,
) -> raw::Status {
  if out.is_null() {
    return raw::ERR_ARG;
  }
  let Some((at, generation)) = alloc_of(token) else {
    return raw::ERR_ARG;
  };
  let mut state = lock_state();
  // The switch of the test: a commit the host refuses leaves the allocation
  // with the plugin.
  if state.refuse_commit {
    return raw::ERR_ARG;
  }
  let Some(entry) = state.pending_li.get_mut(at) else {
    return raw::ERR_ARG;
  };
  // The commit wraps exactly the allocated bytes: a shorter one would expose
  // more of the ArrayBuffer than the plugin filled.
  if !entry.used || entry.generation != generation || len != entry.bytes.len() {
    return raw::ERR_ARG;
  }
  let mut bytes = take(&mut entry.bytes);
  bytes.truncate(len);
  entry.used = false;
  entry.generation = entry.generation.wrapping_add(1);
  // The bytes become a value of JS: the host frees them once no value holds
  // the buffer.
  state.commit_calls += 1;
  let at = state.buf_li.len();
  state.buf_li.push(HostBuf {
    bytes,
    shared: false,
    detached: false,
    immutable: false,
    resizable: false,
    pins: 0,
  });
  state.value_li.push(Some(Value::Buf(at)));
  let word = state.value_li.len();
  unsafe { *out = value_slot(word) };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn buf_abort(_env: *mut Env, token: u64) {
  let Some((at, generation)) = alloc_of(token) else {
    return;
  };
  let mut state = lock_state();
  let Some(entry) = state.pending_li.get_mut(at) else {
    return;
  };
  if !entry.used || entry.generation != generation {
    return;
  }
  entry.used = false;
  entry.bytes = Vec::new();
  entry.generation = entry.generation.wrapping_add(1);
  state.abort_calls += 1;
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn buf_new(
  _env: *mut Env,
  data: *const u8,
  len: usize,
  out: *mut Slot,
) -> raw::Status {
  if out.is_null() || (data.is_null() && len != 0) {
    return raw::ERR_ARG;
  }
  let bytes = if len == 0 {
    Vec::new()
  } else {
    // One copy, as the real host makes it.
    unsafe { slice::from_raw_parts(data, len) }.to_vec()
  };
  let mut state = lock_state();
  state.buf_new_calls += 1;
  let at = state.buf_li.len();
  state.buf_li.push(HostBuf {
    bytes,
    shared: false,
    detached: false,
    immutable: false,
    resizable: false,
    pins: 0,
  });
  state.value_li.push(Some(Value::Buf(at)));
  let word = state.value_li.len();
  unsafe { *out = value_slot(word) };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn buf_pin(
  _env: *mut Env,
  value: raw::Value,
  data: *mut *const u8,
  len: *mut usize,
  pin: *mut raw::BufPin,
) -> raw::Status {
  if data.is_null() || len.is_null() || pin.is_null() {
    return raw::ERR_ARG;
  }
  let Some(Value::Buf(at)) = value_of(value) else {
    return raw::ERR_ARG;
  };
  let mut state = lock_state();
  let Some(buf) = state.buf_li.get(at) else {
    return raw::ERR_ARG;
  };
  if buf.shared || buf.detached || buf.immutable || buf.resizable {
    return raw::ERR_ARG;
  }
  let (first, size) = buf_bytes(buf);
  if let Some(buf) = state.buf_li.get_mut(at) {
    buf.pins += 1;
  }
  state.pin_li.push(Some(at));
  let id = state.pin_li.len() as u64;
  unsafe {
    *data = first;
    *len = size;
    *pin = id;
  }
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn buf_unpin(_env: *mut Env, pin: raw::BufPin) {
  let mut state = lock_state();
  let Some(at) = (pin as usize).checked_sub(1) else {
    return;
  };
  let Some(entry) = state.pin_li.get_mut(at) else {
    return;
  };
  if let Some(buf_at) = entry.take() {
    if let Some(buf) = state.buf_li.get_mut(buf_at) {
      buf.pins = buf.pins.saturating_sub(1);
    }
    state.unpin_calls += 1;
  }
}

/// The life of the bytes of the context, as the plugin holds it (0305).
/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn buf_live(_env: *mut Env) -> *mut raw::BufLive {
  let state = lock_state();
  let Some(live) = state.live else {
    return ptr::null_mut();
  };
  // SAFETY: the block is the one the host of the tests made, and it lives until
  // the last reference goes.
  let block = unsafe { &*(live as *const FakeLive) };
  block.refs.fetch_add(1, Ordering::SeqCst);
  live as *mut raw::BufLive
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn buf_live_release(live: *mut raw::BufLive) {
  if live.is_null() {
    return;
  }
  // SAFETY: the block is the one `buf_live` handed over, and this releases one
  // reference to it.
  let block = unsafe { &*(live as *const FakeLive) };
  if block.refs.fetch_sub(1, Ordering::SeqCst) == 1 {
    // SAFETY: no reference is left, and the block came from `Box::into_raw`.
    unsafe { drop(Box::from_raw(live as *mut FakeLive)) };
  }
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn buf_live_alive(live: *const raw::BufLive) -> i32 {
  if live.is_null() {
    return 0;
  }
  // SAFETY: the block is the one `buf_live` handed over, and the flag is read
  // as long as the caller holds a reference.
  let block = unsafe { &*(live as *const FakeLive) };
  i32::from(block.alive.load(Ordering::SeqCst))
}

/// The wake of a future of the plugin (0306): the id of the future waits in the
/// list the test drains, as the host posts one poll of it.
/// # Safety
/// The word is the one the ABI hands the waker, and it names nothing here.
pub unsafe extern "C" fn wake_waker(ctx: u64) {
  lock_state().wake_li.push(ctx);
}

/// The work of the plugin on a thread of the pool: the thread of the test runs
/// it and then drops it, as the host does, and the test joins it.
/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn spawn_blocking(
  _env: *mut Env,
  desc: *const raw::BlockingDesc,
) -> raw::Status {
  if desc.is_null() {
    return raw::ERR_ARG;
  }
  // SAFETY: the plugin hands the descriptor for the call, and the data lives
  // until the drop the thread runs.
  let desc = unsafe { *desc };
  let (run, drop, data) = (desc.run, desc.drop, desc.data as usize);
  let mut state = lock_state();
  state.spawn_calls += 1;
  // The switch of the test: a host that refuses the work, which leaves the
  // block and the closure with the plugin.
  if state.refuse_spawn {
    return raw::ERR_ARG;
  }
  let handle = spawn(move || {
    let data = data as *mut c_void;
    if let Some(run) = run {
      // SAFETY: the host runs the work of the plugin once, on this thread.
      unsafe { run(data) };
    }
    if let Some(drop) = drop {
      // SAFETY: the host drops the block of the plugin once, after the work.
      unsafe { drop(data) };
    }
  });
  state.thread_li.push(handle);
  raw::OK
}

/// One window call the fake host holds: the operation, the waker of the poll,
/// and the result the UI thread writes.
pub struct FakeCall {
  pub id: u64,
  pub state: CallState,
  pub waker: Option<raw::Waker>,
  pub result: FakeResult,
  // The task of `ui_post` that waits in `ui_li`, where the call has one.
  pub ui: usize,
}

pub enum CallState {
  Pending,
  Done,
  Cancelled,
}

/// One task the plugin posted for the UI thread.
pub struct FakeUi {
  pub token: u64,
  pub run: Option<raw::UiRun>,
  pub drop: Option<raw::DropFn>,
  pub data: usize,
  pub cancelled: bool,
}

/// One subscription of the context, with the callback and the data the host
/// drops once.
pub struct FakeSub {
  pub id: u64,
  pub cb: Option<raw::EventCb>,
  pub data: usize,
  pub drop: Option<raw::DropFn>,
  pub dropped: usize,
  pub active: bool,
}

/// What a call of the fake host answers, as plain values: the record of the
/// host is shared between its thread and the test thread.
#[derive(Clone)]
pub struct FakeResult {
  pub status: raw::Status,
  pub code: i32,
  pub window_id: i64,
  pub width: i32,
  pub height: i32,
  pub message: String,
}

/// A result that names nothing, as the fake host answers one.
pub fn empty_result() -> FakeResult {
  FakeResult {
    status: raw::OK,
    code: 0,
    window_id: 0,
    width: 0,
    height: 0,
    message: String::new(),
  }
}

/// The slot of a result, as `call_take` writes it.
pub fn result_slot(result: &FakeResult) -> raw::CallResult {
  raw::CallResult {
    abi_version: raw::ABI_VERSION,
    struct_size: size_of::<raw::CallResult>() as u32,
    status: result.status,
    code: result.code,
    window_id: result.window_id,
    generation: 1,
    cap: 0,
    subscription: 0,
    state: raw::WindowState {
      bounds: raw::Rect {
        x: 0,
        y: 0,
        width: result.width,
        height: result.height,
      },
      show: raw::SHOW_NORMAL,
      on_top: 0,
      focused: 0,
    },
    message: raw::Str {
      data: ptr::null(),
      len: 0,
    },
  }
}

thread_local! {
  /// The message of the result `call_take` answered last, alive until the next
  /// take on this thread: the slot of the result borrows its bytes.
  static CALL_MESSAGE: RefCell<String> =
    const { RefCell::new(String::new()) };
}

/// The identity of the caller of the tests.
const CALLER_ORIGIN: &[u8] = b"https://test";

pub fn fake_caller() -> raw::Caller {
  raw::Caller {
    abi_version: raw::ABI_VERSION,
    struct_size: size_of::<raw::Caller>() as u32,
    kind: lock_state().caller_kind,
    window_id: 1,
    context: 7,
    token_hi: 11,
    token_lo: 12,
    origin: raw::Str {
      data: CALLER_ORIGIN.as_ptr().cast(),
      len: CALLER_ORIGIN.len(),
    },
  }
}

fn waker_of(call: *const raw::Call) -> raw::Waker {
  if call.is_null() {
    return raw::Waker { ctx: 0, wake: None };
  }
  // SAFETY: the pointer is the call descriptor the plugin handed over.
  unsafe { (*call).waker }
}

/// Holds the waker of an operation and answers its token: the UI thread of the
/// tests completes it later.
pub fn start_op(op: &str, waker: raw::Waker) -> Result<u64, raw::Status> {
  let mut state = lock_state();
  if let Some(status) = state.next_error.take() {
    return Err(status);
  }
  state.next_call_id += 1;
  let id = state.next_call_id;
  state.op_li.push(op.to_owned());
  state.call_li.push(Some(FakeCall {
    id,
    state: CallState::Pending,
    waker: Some(waker),
    result: empty_result(),
    ui: usize::MAX,
  }));
  Ok(id)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn caller_get(_env: *mut Env, out: *mut raw::Caller) -> raw::Status {
  if out.is_null() {
    return raw::ERR_ARG;
  }
  unsafe { *out = fake_caller() };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_cap(_env: *mut Env, out: *mut u32) -> raw::Status {
  if out.is_null() {
    return raw::ERR_ARG;
  }
  unsafe { *out = lock_state().cap_bits };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_create(
  _env: *mut Env,
  _caller: *const raw::Caller,
  options: *const raw::WindowOptions,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  if out_token.is_null() {
    return raw::ERR_ARG;
  }
  // What the ask of the test named, for the test to read back.
  if !options.is_null() {
    // SAFETY: the plugin lends the options for the call.
    let ask = unsafe { *options };
    let mut state = lock_state();
    state.create_mode = ask.mode;
    state.create_show = ask.show;
    state.create_center = ask.center;
    state.create_parent = ask.parent;
  }
  match start_op("create", waker_of(call)) {
    Ok(token) => {
      // The UI thread of the tests names window 5 for every window it makes.
      let at = lock_state()
        .call_li
        .iter()
        .rposition(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
        .expect("the call of the test");
      lock_state().call_li[at]
        .as_mut()
        .expect("the call")
        .result
        .window_id = 5;
      unsafe { *out_token = token };
      raw::OK
    }
    Err(status) => status,
  }
}

/// The operations of a window that take no value but the id.
fn window_op(op: &str, call: *const raw::Call, out_token: *mut raw::CallToken) -> raw::Status {
  if out_token.is_null() {
    return raw::ERR_ARG;
  }
  match start_op(op, waker_of(call)) {
    Ok(token) => {
      unsafe { *out_token = token };
      raw::OK
    }
    Err(status) => status,
  }
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_close(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("close", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_show(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("show", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_hide(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("hide", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_bounds_get(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  let status = window_op("bounds_get", call, out_token);
  if status == raw::OK {
    let token = unsafe { *out_token };
    let at = lock_state()
      .call_li
      .iter()
      .rposition(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
      .expect("the call of the test");
    let mut state = lock_state();
    let result = &mut state.call_li[at].as_mut().expect("the call").result;
    result.width = 800;
    result.height = 600;
  }
  status
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_bounds_set(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  _bounds: *const raw::Rect,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("bounds_set", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_move(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  _x: i32,
  _y: i32,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("move", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_drag(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("drag", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_ignore_mouse(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  _ignore: i32,
  _forward: i32,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("ignore_mouse", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_shape_set(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  _shape: u32,
  _shape_have: u32,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("shape_set", call, out_token)
}

// The window operations of 1303. The text operations keep the text the plugin
// sent, and `title_get` answers it back as the message of the result.
/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_title_get(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  let status = window_op("title_get", call, out_token);
  if status == raw::OK {
    let token = unsafe { *out_token };
    let mut state = lock_state();
    let at = state
      .call_li
      .iter()
      .rposition(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
      .expect("the call of the test");
    let text = state.title.clone();
    let result = &mut state.call_li[at].as_mut().expect("the call").result;
    result.message = text;
  }
  status
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_title_set(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  title: raw::Str,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  // SAFETY: the plugin lends the bytes of the text for the call.
  let text = if title.data.is_null() {
    String::new()
  } else {
    let bytes = unsafe { from_raw_parts(title.data.cast::<u8>(), title.len) };
    String::from_utf8_lossy(bytes).into_owned()
  };
  lock_state().title = text;
  window_op("title_set", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_focus(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("focus", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_minimize(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("minimize", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_maximize(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("maximize", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_restore(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("restore", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_set(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  bounds: *const raw::Rect,
  title: *const raw::Str,
  shape: u32,
  shape_have: u32,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  let mut state = lock_state();
  state.set_shape = (shape, shape_have);
  if !bounds.is_null() {
    // SAFETY: the plugin lends the rectangle for the call.
    let rect = unsafe { *bounds };
    state.set_bounds = (rect.x, rect.y, rect.width, rect.height);
  } else {
    state.set_bounds = (0, 0, 0, 0);
  }
  if !title.is_null() {
    // SAFETY: the plugin lends the bytes of the text for the call.
    let text = unsafe { *title };
    if !text.data.is_null() {
      let bytes = unsafe { from_raw_parts(text.data.cast::<u8>(), text.len) };
      state.title = String::from_utf8_lossy(bytes).into_owned();
    }
  }
  drop(state);
  window_op("set", call, out_token)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_on(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  _kind_mask: u32,
  cb: Option<raw::EventCb>,
  data: *mut c_void,
  drop: Option<raw::DropFn>,
  _call: *const raw::Call,
  out_subscription: *mut u64,
  _out_token: *mut raw::CallToken,
) -> raw::Status {
  if out_subscription.is_null() {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  // The switch of the test: a subscription the UI thread refuses, whose data
  // stays with the plugin.
  if let Some(status) = state.next_error.take() {
    return status;
  }
  state.next_sub_id += 1;
  let id = state.next_sub_id;
  state.sub_li.push(Some(FakeSub {
    id,
    cb,
    data: data as usize,
    drop,
    dropped: 0,
    active: true,
  }));
  unsafe { *out_subscription = id };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_off(
  _env: *mut Env,
  _caller: *const raw::Caller,
  subscription: u64,
) -> raw::Status {
  let mut state = lock_state();
  // The switch of the test: an unsubscribe the UI thread refuses.
  if let Some(status) = state.next_error.take() {
    return status;
  }
  drop(state);
  drop_subscription(subscription);
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn ui_post(
  _env: *mut Env,
  _caller: *const raw::Caller,
  task: *const raw::UiTask,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  if task.is_null() || out_token.is_null() {
    return raw::ERR_ARG;
  }
  // SAFETY: the plugin hands the task over for the call.
  let task = unsafe { *task };
  let token = match start_op("ui_post", waker_of(call)) {
    Ok(token) => token,
    Err(status) => return status,
  };
  let mut state = lock_state();
  let ui = state.ui_li.len();
  state.ui_li.push(FakeUi {
    token,
    run: task.run,
    drop: task.drop,
    data: task.data as usize,
    cancelled: false,
  });
  let at = state
    .call_li
    .iter()
    .rposition(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
    .expect("the call of the test");
  state.call_li[at].as_mut().expect("the call").ui = ui;
  unsafe { *out_token = token };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn call_take(
  _env: *mut Env,
  token: raw::CallToken,
  out: *mut raw::CallResult,
) -> raw::Status {
  if out.is_null() {
    return raw::ERR_ARG;
  }
  let result = {
    let mut state = lock_state();
    let Some(at) = state
      .call_li
      .iter()
      .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
    else {
      return raw::ERR_CLOSED;
    };
    match state.call_li[at].as_ref().expect("the call").state {
      CallState::Pending => return raw::PENDING,
      CallState::Cancelled => {
        state.call_li[at] = None;
        return raw::ERR_CLOSED;
      }
      CallState::Done => {
        let call = state.call_li[at].take().expect("the call");
        call.result
      }
    }
  };
  let mut slot = result_slot(&result);
  // The message of the result is borrowed for this call: the thread keeps the
  // bytes the plugin reads after this entry returns.
  CALL_MESSAGE.with(|message| {
    *message.borrow_mut() = result.message;
    let text = message.borrow();
    slot.message = raw::Str {
      data: text.as_ptr().cast(),
      len: text.len(),
    };
  });
  unsafe { *out = slot };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn call_cancel(_env: *mut Env, token: raw::CallToken) {
  let mut state = lock_state();
  let Some(at) = state
    .call_li
    .iter()
    .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
  else {
    return;
  };
  let call = state.call_li[at].as_mut().expect("the call");
  if !matches!(call.state, CallState::Pending) {
    return;
  }
  call.state = CallState::Cancelled;
  call.waker = None;
  let ui = call.ui;
  // A task that never ran frees its block on this thread, as the host does.
  if let Some(task) = state.ui_li.get_mut(ui) {
    task.cancelled = true;
    if let Some(drop_fn) = task.drop.take() {
      unsafe { drop_fn(task.data as *mut c_void) };
    }
    task.data = 0;
  }
}

/// Completes the call `token` with `status`, as the UI thread of the host does:
/// the waker of the plugin fires, and a zero waker frees the slot at once.
pub fn complete_call(token: u64, status: raw::Status) {
  // The result the operation answered at start names the window and its
  // bounds: the completion only says how it went.
  let mut result = {
    let state = lock_state();
    state
      .call_li
      .iter()
      .flatten()
      .find(|call| call.id == token)
      .map_or_else(empty_result, |call| call.result.clone())
  };
  result.status = status;
  complete_call_result(token, result);
}

/// Completes the call `token` with `result`, as the UI thread of the host does.
pub fn complete_call_result(token: u64, result: FakeResult) {
  let waker = {
    let mut state = lock_state();
    let Some(at) = state
      .call_li
      .iter()
      .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
    else {
      panic!("the call of the test");
    };
    let call = state.call_li[at].as_mut().expect("the call");
    assert!(
      matches!(call.state, CallState::Pending),
      "the call is pending"
    );
    call.result = result;
    call.state = CallState::Done;
    call.waker.take()
  };
  match waker {
    Some(waker) if waker.ctx != 0 => {
      if let Some(wake) = waker.wake {
        // SAFETY: the waker is the one of the plugin, and the id names it.
        unsafe { wake(waker.ctx) };
      }
    }
    // A fire-and-forget call has no future to wake: the host frees the slot.
    _ => {
      let mut state = lock_state();
      let at = state
        .call_li
        .iter()
        .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
        .expect("the call of the test");
      state.call_li[at] = None;
    }
  }
}

/// Runs the tasks the plugin posted for the UI thread, each once: the run, the
/// drop, then the completion of its call.
pub fn run_ui_tasks() {
  let task_li = take(&mut lock_state().ui_li);
  for task in task_li {
    if task.cancelled {
      continue;
    }
    let status = match task.run {
      Some(run) => unsafe { run(task.data as *mut c_void) },
      None => raw::ERR_ARG,
    };
    if let Some(drop_fn) = task.drop {
      unsafe { drop_fn(task.data as *mut c_void) };
    }
    complete_call(task.token, status);
  }
}

/// Drops the data of a subscription once, and stops its events.
pub fn drop_subscription(id: u64) {
  let mut state = lock_state();
  let Some(at) = state
    .sub_li
    .iter()
    .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == id))
  else {
    return;
  };
  let sub = state.sub_li[at].as_mut().expect("the subscription");
  if !sub.active {
    return;
  }
  sub.active = false;
  sub.dropped += 1;
  let (drop_fn, data) = (sub.drop, sub.data);
  drop(state);
  if let Some(drop_fn) = drop_fn {
    unsafe { drop_fn(data as *mut c_void) };
  }
}

/// Delivers one event of `kind` to the subscription `id`, as the UI thread of
/// the host does on the thread of the context.
pub fn deliver_event_kind(id: u64, kind: raw::EventKind) {
  let (cb, data, active) = {
    let state = lock_state();
    let Some(sub) = state.sub_li.iter().flatten().find(|sub| sub.id == id) else {
      return;
    };
    (sub.cb, sub.data, sub.active)
  };
  if !active {
    return;
  }
  if let Some(cb) = cb {
    let event = raw::Event {
      kind,
      window_id: 1,
      generation: 1,
      state: raw::WindowState::default(),
    };
    unsafe { cb(env(), data as *mut c_void, &event) };
  }
}

/// Delivers one shown event to the subscription `id`.
pub fn deliver_event(id: u64) {
  deliver_event_kind(id, raw::EVENT_SHOWN);
}

/// The tokens of the calls the UI thread has not completed yet.
pub fn pending_tokens() -> Vec<u64> {
  lock_state()
    .call_li
    .iter()
    .flatten()
    .filter(|call| matches!(call.state, CallState::Pending))
    .map(|call| call.id)
    .collect()
}

/// The one token of a call the UI thread has not completed yet.
pub fn pending_token() -> u64 {
  let token_li = pending_tokens();
  assert_eq!(token_li.len(), 1, "one call is pending");
  token_li[0]
}

/// The operations the host took since the last reset.
pub fn take_ops() -> Vec<String> {
  take(&mut lock_state().op_li)
}

/// The state of the window group of the tests, from a clean start.
pub fn reset_window() {
  let mut state = lock_state();
  state.call_li.clear();
  state.ui_li.clear();
  state.sub_li.clear();
  state.op_li.clear();
  state.next_call_id = 0;
  state.next_sub_id = 0;
  state.next_error = None;
  state.title.clear();
  state.set_bounds = (0, 0, 0, 0);
  state.set_shape = (0, 0);
  state.create_mode = 0;
  state.create_show = 0;
  state.create_center = 0;
  state.create_parent = 0;
}

/// The slot of a wrapper object, as an argument of `TAG_RES`.
pub fn res_slot(word: raw::Value) -> Slot {
  Slot {
    tag: raw::TAG_RES,
    u: SlotU { val: word },
  }
}

/// The value of a resource goes, as V8 does once the wrapper of it is gone: the
/// host calls the drop of the type, once.
pub fn finalize_res(at: usize) {
  let (ptr, drop) = {
    let mut locked = lock_state();
    let held = &mut locked.res_li[at];
    if held.taken {
      return;
    }
    held.taken = true;
    held.dropped += 1;
    let bytes = held.bytes;
    let taken = (held.ptr, held.drop);
    locked.accounted -= bytes;
    taken
  };
  if let Some(drop) = drop {
    unsafe { drop(ptr as *mut c_void) };
  }
}

/// The JS function of a closure goes, as V8 does once no reference to it is
/// left: the host drops what the closure holds, once.
pub fn finalize_closure(at: usize) {
  let (data, drop) = {
    let mut locked = lock_state();
    let Some(Some(closure)) = locked.closure_li.get_mut(at) else {
      return;
    };
    closure.dropped += 1;
    (closure.data, closure.drop)
  };
  if let Some(drop) = drop {
    unsafe { drop(data as *mut c_void) };
  }
}

pub fn none_slot() -> Slot {
  Slot {
    tag: raw::TAG_NONE,
    u: SlotU { u64: 0 },
  }
}

pub fn u32_slot(value: u32) -> Slot {
  Slot {
    tag: raw::TAG_U32,
    u: SlotU { u32: value },
  }
}

pub fn i32_slot(value: i32) -> Slot {
  Slot {
    tag: raw::TAG_I32,
    u: SlotU { i32: value },
  }
}

pub fn i64_slot(value: i64) -> Slot {
  Slot {
    tag: raw::TAG_I64,
    u: SlotU { i64: value },
  }
}

pub fn u64_slot(value: u64) -> Slot {
  Slot {
    tag: raw::TAG_U64,
    u: SlotU { u64: value },
  }
}

pub fn bool_slot(value: bool) -> Slot {
  Slot {
    tag: raw::TAG_BOOL,
    u: SlotU {
      b: i32::from(value),
    },
  }
}

pub fn f64_slot(value: f64) -> Slot {
  Slot {
    tag: raw::TAG_F64,
    u: SlotU { f64: value },
  }
}

pub fn str_slot(text: &str) -> Slot {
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

pub fn value_slot(word: raw::Value) -> Slot {
  Slot {
    tag: raw::TAG_VALUE,
    u: SlotU { val: word },
  }
}

/// What the fake host makes of a value for a slot of `tag`.
fn to_slot(value: &Value, tag: Tag, out: &mut Slot) {
  // A container, a resource, a function or a buffer asked for as a value
  // crosses as the word of a value of the table: the plugin reads it back
  // with the same word.
  if tag == raw::TAG_VALUE
    && matches!(
      value,
      Value::Arr(_) | Value::Obj(_) | Value::Res(_) | Value::Fn(_) | Value::Buf(_)
    )
  {
    out.tag = raw::TAG_VALUE;
    out.u.val = push(value.clone());
    return;
  }
  match (value, tag) {
    (Value::Bool(value), raw::TAG_BOOL) => {
      out.tag = raw::TAG_BOOL;
      out.u.b = i32::from(*value);
    }
    (Value::I32(value), raw::TAG_I32) => {
      out.tag = raw::TAG_I32;
      out.u.i32 = *value;
    }
    (Value::U32(value), raw::TAG_U32) => {
      out.tag = raw::TAG_U32;
      out.u.u32 = *value;
    }
    (Value::F64(value), raw::TAG_F64) => {
      out.tag = raw::TAG_F64;
      out.u.f64 = *value;
    }
    (Value::I64(value), raw::TAG_I64) => {
      out.tag = raw::TAG_I64;
      out.u.i64 = *value;
    }
    (Value::U64(value), raw::TAG_U64) => {
      out.tag = raw::TAG_U64;
      out.u.u64 = *value;
    }
    (Value::Str(value), raw::TAG_STR) => {
      // The bytes of the slot outlive the value the table holds.
      let text: Box<str> = value.as_str().into();
      let (data, len) = (text.as_ptr().cast::<c_char>(), text.len());
      lock_state().retain_li.push(text);
      out.tag = raw::TAG_STR;
      out.u.str = Str { data, len };
    }
    (Value::Buf(at), raw::TAG_BUF | raw::TAG_BUF_MUT) => {
      let state = lock_state();
      let Some(buf) = state.buf_li.get(*at) else {
        out.tag = raw::TAG_NONE;
        return;
      };
      // A buffer to write must be one no one else may change under the borrow:
      // no other thread, no resize, and no pin that outlives the call.
      if tag == raw::TAG_BUF_MUT
        && (buf.shared || buf.detached || buf.immutable || buf.resizable || buf.pins != 0)
      {
        out.tag = raw::TAG_NONE;
        return;
      }
      let (data, len) = buf_bytes(buf);
      drop(state);
      out.tag = tag;
      out.u.buf = raw::Buf { data, len };
    }
    _ => out.tag = raw::TAG_NONE,
  }
}

/// What the fake host keeps of a slot.
pub fn from_slot(slot: &Slot) -> Value {
  match slot.tag {
    raw::TAG_BOOL => Value::Bool(unsafe { slot.u.b != 0 }),
    raw::TAG_I32 => Value::I32(unsafe { slot.u.i32 }),
    raw::TAG_U32 => Value::U32(unsafe { slot.u.u32 }),
    raw::TAG_I64 => Value::I64(unsafe { slot.u.i64 }),
    raw::TAG_U64 => Value::U64(unsafe { slot.u.u64 }),
    raw::TAG_F64 => Value::F64(unsafe { slot.u.f64 }),
    raw::TAG_STR => {
      let (data, len) = unsafe { (slot.u.str.data, slot.u.str.len) };
      if data.is_null() {
        return Value::Str(String::new());
      }
      let bytes = unsafe { slice::from_raw_parts(data.cast::<u8>(), len) };
      Value::Str(String::from_utf8_lossy(bytes).into_owned())
    }
    raw::TAG_VALUE => value_of(unsafe { slot.u.val }).unwrap_or(Value::None),
    _ => Value::None,
  }
}

/// The isolate of a fast call of the tests: `fast_env_of` answers the env of
/// the call for it alone, and none for any other, as a host with no context
/// on the isolate does.
pub fn fast_isolate() -> *mut c_void {
  (usize::MAX - 7) as *mut c_void
}

/// The env of the context of a fast call (0307), as the host of the tests
/// answers it.
/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn fast_env_of(isolate: *mut c_void) -> *mut Env {
  if isolate == fast_isolate() {
    env()
  } else {
    ptr::null_mut()
  }
}

/// The table of the host of the tests, installed once for the process.
pub fn install() -> &'static Host {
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
      caller_get: Some(caller_get),
      window_cap: Some(window_cap),
      window_create: Some(window_create),
      window_close: Some(window_close),
      window_show: Some(window_show),
      window_hide: Some(window_hide),
      window_bounds_get: Some(window_bounds_get),
      window_bounds_set: Some(window_bounds_set),
      window_move: Some(window_move),
      window_drag: Some(window_drag),
      window_ignore_mouse: Some(window_ignore_mouse),
      window_shape_set: Some(window_shape_set),
      window_on: Some(window_on),
      window_off: Some(window_off),
      ui_post: Some(ui_post),
      call_take: Some(call_take),
      call_cancel: Some(call_cancel),
      window_title_get: Some(window_title_get),
      window_title_set: Some(window_title_set),
      window_focus: Some(window_focus),
      window_minimize: Some(window_minimize),
      window_maximize: Some(window_maximize),
      window_restore: Some(window_restore),
      window_set: Some(window_set),
      value_call: Some(value_call),
      channel_new: Some(channel_new),
      channel_call: Some(channel_call),
      channel_emit: Some(channel_emit),
      channel_drop: Some(channel_drop),
      add_method: Some(add_method),
      fast_env_of: Some(fast_env_of),
    };
    let live = Box::into_raw(Box::new(FakeLive {
      refs: AtomicUsize::new(1),
      alive: AtomicBool::new(true),
    }));
    lock_state().live = Some(live as usize);
    let host: &'static Host = Box::leak(Box::new(host));
    // SAFETY: the table lives for the process.
    unsafe { entry::set_host(host) };
    host
  })
}

/// Registers the plugin with the host of the tests, once: the resources need
/// their types in the table of the host.
pub fn res_at(word: raw::Value) -> usize {
  let Some(Value::Res(at)) = value_of(word) else {
    panic!("the value is a wrapper of a resource");
  };
  at
}

/// A buffer of the host, and the index of its entry in the table.
pub fn buffer_of(bytes: &[u8]) -> usize {
  let mut state = lock_state();
  state.buf_li.push(HostBuf {
    bytes: bytes.to_vec(),
    shared: false,
    detached: false,
    immutable: false,
    resizable: false,
    pins: 0,
  });
  state.buf_li.len() - 1
}

/// The buffer `at` as a value of the call.
pub fn buf_word(at: usize) -> raw::Value {
  push(Value::Buf(at))
}

/// The slot of a buffer `at` for an argument of `tag`.
pub fn buf_slot(at: usize, tag: Tag) -> Slot {
  let mut slot = none_slot();
  to_slot(&Value::Buf(at), tag, &mut slot);
  slot
}

/// The bytes of the buffer `at`.
pub fn buf_text(at: usize) -> Vec<u8> {
  lock_state().buf_li[at].bytes.clone()
}

/// The pins the context holds.
pub fn pinned_count() -> usize {
  lock_state().pin_li.iter().flatten().count()
}

/// The close of a context: the flag of its life goes down, and the allocations
/// that were not committed and the pins go, as the host frees them when a
/// context goes away. The life block stays for the values that still hold a
/// reference to it.
pub fn close_context() {
  let mut state = lock_state();
  if let Some(live) = state.live {
    // SAFETY: the block is the one `install` made, and the references of the
    // values of the plugin keep it alive.
    let block = unsafe { &*(live as *const FakeLive) };
    block.alive.store(false, Ordering::SeqCst);
  }
  for entry in &mut state.pending_li {
    entry.used = false;
    entry.bytes = Vec::new();
  }
  for entry in &mut state.buf_li {
    entry.pins = 0;
  }
  state.pin_li.clear();
}

/// The life of a fresh context, for the tests that follow one that closed: the
/// values of the closed one keep their dead block.
pub fn reopen_context() {
  let live = Box::into_raw(Box::new(FakeLive {
    refs: AtomicUsize::new(1),
    alive: AtomicBool::new(true),
  }));
  lock_state().live = Some(live as usize);
}

/// The word of the key `text`, interned once.
pub fn key_of(text: &str) -> u32 {
  // SAFETY: the bytes live for the call, and the host keeps its own copy.
  unsafe { key_intern(env(), text.as_ptr().cast(), text.len()) }
}

/// The env of a call of the tests. The host calls ignore it.
pub fn env() -> *mut Env {
  ptr::NonNull::<Env>::dangling().as_ptr()
}
