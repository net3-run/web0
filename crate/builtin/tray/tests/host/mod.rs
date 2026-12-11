//! The host of the tests: every function of the plugin runs through its
//! entry with slots the tests fill, and the values the host keeps stay in a
//! table of the test process. The UI tasks a call posts wait in a list the
//! test drains, where it decides whether the closure runs: the closures of
//! this plugin touch AppKit, which a test must not.

use core::{
  ffi::{CStr, c_char, c_void},
  mem::size_of,
  ptr, slice,
};
use std::{
  cell::RefCell,
  collections::BTreeMap,
  env::set_var,
  mem::take,
  sync::{
    Mutex, MutexGuard, OnceLock,
    atomic::{AtomicBool, AtomicUsize, Ordering},
  },
};

use web0_plugin::{
  entry,
  raw::{self, Env, FnDesc, Host, ObjDesc, Slot, SlotU, Status, Str, Tag, Value, Waker},
};
use web0_plugin_tray::api::__web0_method_li;

thread_local! {
  // The message of a thrown error or of a taken result, alive until the next
  // call on this thread: the slots the host fills borrow their bytes.
  static MESSAGE: RefCell<Box<str>> = RefCell::new(Box::from(""));
}

/// A value of the host of the tests.
#[derive(Clone, Debug, PartialEq)]
#[allow(dead_code)]
pub enum ValueOf {
  Bool(bool),
  I32(i32),
  U32(u32),
  F64(f64),
  U64(u64),
  Str(String),
  Obj(BTreeMap<u32, ValueOf>),
  Arr(Vec<Option<ValueOf>>),
  /// The wrapper object of the resource `at`.
  Res(usize),
  /// The buffer `at` of the host.
  Buf(usize),
  /// A function of the page.
  Fn,
  None,
}

/// A type the plugin registered.
struct TypeEntry {
  type_id: usize,
  #[allow(dead_code)]
  name: String,
  drop: Option<raw::DropFn>,
}

/// A method of a resource type the plugin registered (0308).
#[allow(dead_code)]
struct MethodEntry {
  #[allow(dead_code)]
  type_id: usize,
  #[allow(dead_code)]
  name: String,
  entry: raw::Entry,
}

/// One resource the host holds for a wrapper object.
#[allow(dead_code)]
struct Held {
  type_id: usize,
  ptr: usize,
  drop: Option<raw::DropFn>,
  taken: bool,
  shared: u32,
  exclusive: bool,
}

/// One value of the handle table of the context.
struct Kept {
  generation: u32,
  value: Option<ValueOf>,
  used: bool,
}

/// One call the UI thread of the tests completes later.
struct FakeCall {
  id: u64,
  done: bool,
  waker: Option<Waker>,
  status: Status,
  /// The task of `ui_post` that waits in `ui_li`, where the call has one.
  ui: Option<usize>,
}

/// One task the plugin posted for the UI thread.
struct FakeUi {
  token: u64,
  run: Option<raw::UiRun>,
  drop: Option<raw::DropFn>,
  data: usize,
  cancelled: bool,
}

/// One future the host still polls, and the promise it made of it.
struct FakeFuture {
  id: u64,
  poll: Option<raw::FuturePoll>,
  drop: Option<raw::DropFn>,
  data: usize,
  promise: Promise,
  finished: bool,
}

/// A function of the page the host kept for a channel (0308).
struct FakeChannel {
  id: u64,
  closed: bool,
}

/// What a call threw, as the host of the tests keeps it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Thrown {
  pub kind: raw::ErrKind,
  pub message: String,
}

/// What a promise of an async entry settled with.
#[derive(Clone, Debug, PartialEq)]
pub enum Promise {
  Pending,
  Settled { tag: Tag, bits: u64 },
  Rejected(Thrown),
}

/// The state of the host: the values it made, the keys it interned, the
/// resources it holds, the handles of the plugin, what the last call threw,
/// and the calls, tasks and channels of the groups of 1302 and 0308.
#[derive(Default)]
struct State {
  value_li: Vec<Option<ValueOf>>,
  key_li: Vec<String>,
  thrown: Option<Thrown>,
  registered: Vec<String>,
  obj_li: Vec<TypeEntry>,
  method_li: Vec<MethodEntry>,
  res_li: Vec<Held>,
  borrow_li: Vec<(usize, bool)>,
  handle_li: Vec<Kept>,
  free_li: Vec<usize>,
  call_li: Vec<Option<FakeCall>>,
  ui_li: Vec<FakeUi>,
  next_call_id: u64,
  op_li: Vec<String>,
  future_li: Vec<Option<FakeFuture>>,
  next_future_id: u64,
  wake_li: Vec<u64>,
  channel_li: Vec<FakeChannel>,
  next_channel_id: u64,
  // The buffers of the context, the pins of the values of JS, and the life
  // of the bytes of the context (0305).
  buf_li: Vec<Vec<u8>>,
  pin_li: Vec<Option<usize>>,
  live: usize,
}

fn state() -> &'static Mutex<State> {
  static STATE: OnceLock<Mutex<State>> = OnceLock::new();
  STATE.get_or_init(|| Mutex::new(State::default()))
}

fn lock_state() -> MutexGuard<'static, State> {
  state().lock().unwrap_or_else(|poison| poison.into_inner())
}

/// A test of the files runs alone: the state of the host is one for the
/// process, and the tests of one file take it turn by turn.
pub fn serial() -> MutexGuard<'static, ()> {
  static TEST: Mutex<()> = Mutex::new(());
  TEST.lock().unwrap_or_else(|poison| poison.into_inner())
}

fn value_of(word: Value) -> Option<ValueOf> {
  let state = lock_state();
  let at = word.checked_sub(1)?;
  state.value_li.get(at).cloned().flatten()
}

fn push(value: ValueOf) -> Value {
  let mut state = lock_state();
  state.value_li.push(Some(value));
  state.value_li.len() as Value
}

/// What the last call of the thread threw.
pub fn thrown() -> Option<Thrown> {
  lock_state().thrown.clone()
}

/// The names of the functions the host registered.
pub fn registered() -> Vec<String> {
  lock_state().registered.clone()
}

/// The ids of the calls the UI thread has not completed yet.
pub fn pending_token_li() -> Vec<u64> {
  lock_state()
    .call_li
    .iter()
    .flatten()
    .filter(|call| !call.done)
    .map(|call| call.id)
    .collect()
}

/// The one token of a call the UI thread has not completed yet.
pub fn pending_token() -> u64 {
  let token_li = pending_token_li();
  assert_eq!(token_li.len(), 1, "one call is pending");
  token_li[0]
}

/// What the host took since the last reset.
pub fn take_ops() -> Vec<String> {
  take(&mut lock_state().op_li)
}

/// How many channels of the context the host holds.
pub fn channel_count() -> usize {
  lock_state().channel_li.len()
}

/// Whether the channel `at` of the context is closed, as `channel_drop`
/// left it.
pub fn channel_closed_at(at: usize) -> bool {
  lock_state()
    .channel_li
    .get(at)
    .is_some_and(|channel| channel.closed)
}

/// How many wrappers of resources the host holds.
pub fn res_count() -> usize {
  lock_state().res_li.len()
}

/// The id of the key `text`, as the host of the tests interns it.
pub fn key_id(text: &str) -> u32 {
  unsafe { key_intern(ptr::null_mut(), text.as_ptr().cast(), text.len()) }
}

/// Keeps the bytes of a message for the slots of this thread.
fn retain_message(text: String) -> Str {
  let text: Box<str> = text.into();
  let (data, len) = (text.as_ptr().cast::<c_char>(), text.len());
  MESSAGE.with(|slot| *slot.borrow_mut() = text);
  Str { data, len }
}

// The host calls, in the order of the table of the ABI.

unsafe extern "C" fn add_fn(_host: *const Host, desc: *const FnDesc) -> Status {
  let name = unsafe { CStr::from_ptr((*desc).name) };
  lock_state()
    .registered
    .push(name.to_string_lossy().into_owned());
  raw::OK
}

unsafe extern "C" fn add_obj(_host: *const Host, desc: *const ObjDesc) -> Status {
  let desc = unsafe { &*desc };
  let name = unsafe { CStr::from_ptr(desc.type_name) };
  let mut state = lock_state();
  if state
    .obj_li
    .iter()
    .any(|entry| entry.type_id == desc.type_id as usize)
  {
    return raw::ERR_ARG;
  }
  state.obj_li.push(TypeEntry {
    type_id: desc.type_id as usize,
    name: name.to_string_lossy().into_owned(),
    drop: desc.drop,
  });
  raw::OK
}

unsafe extern "C" fn add_method(
  _host: *const Host,
  type_id: *const c_void,
  desc: *const FnDesc,
) -> Status {
  let desc = unsafe { &*desc };
  let name = unsafe { CStr::from_ptr(desc.name) };
  let Some(entry) = desc.entry else {
    return raw::ERR_ARG;
  };
  let mut state = lock_state();
  if state.obj_li.is_empty() {
    return raw::ERR_ARG;
  }
  state.method_li.push(MethodEntry {
    type_id: type_id as usize,
    name: name.to_string_lossy().into_owned(),
    entry,
  });
  raw::OK
}

unsafe extern "C" fn key_intern(_env: *mut Env, key: *const c_char, len: usize) -> u32 {
  let bytes = unsafe { slice::from_raw_parts(key.cast::<u8>(), len) };
  let text = String::from_utf8_lossy(bytes).into_owned();
  let mut state = lock_state();
  if let Some(at) = state.key_li.iter().position(|key| *key == text) {
    return u32::try_from(at).unwrap_or(u32::MAX) + 1;
  }
  state.key_li.push(text);
  u32::try_from(state.key_li.len()).unwrap_or(u32::MAX)
}

unsafe extern "C" fn obj_get(
  _env: *mut Env,
  obj: Value,
  key: u32,
  tag: Tag,
  out: *mut Slot,
) -> Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  let Some(value) = value_of(obj) else {
    return raw::ERR_ARG;
  };
  let key_text = {
    let state = lock_state();
    state
      .key_li
      .get(usize::try_from(key).unwrap_or(usize::MAX).saturating_sub(1))
      .cloned()
  };
  match value {
    // An array owns `length`, and its named properties are none of the fake
    // host's business.
    ValueOf::Arr(items) => {
      if key_text.as_deref() == Some("length") {
        let len = u32::try_from(items.len()).unwrap_or(u32::MAX);
        to_slot(&ValueOf::U32(len), tag, out);
      }
      raw::OK
    }
    ValueOf::Obj(map) => {
      if let Some(value) = map.get(&key) {
        slot_of_value(value, tag, out);
      }
      raw::OK
    }
    _ => raw::ERR_ARG,
  }
}

/// The slot of a value the host keeps: a container crosses as the value of
/// the call that names it, and a scalar as the value of its own tag.
fn slot_of_value(value: &ValueOf, tag: Tag, out: &mut Slot) {
  if tag == raw::TAG_VALUE
    && matches!(
      value,
      ValueOf::Arr(_) | ValueOf::Obj(_) | ValueOf::Res(_) | ValueOf::Buf(_) | ValueOf::Fn
    )
  {
    *out = value_slot(push(value.clone()));
    return;
  }
  to_slot(value, tag, out);
}

unsafe extern "C" fn arr_get(
  _env: *mut Env,
  arr: Value,
  at: u32,
  tag: Tag,
  out: *mut Slot,
) -> Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  let Some(ValueOf::Arr(items)) = value_of(arr) else {
    return raw::ERR_ARG;
  };
  let Some(Some(value)) = items.get(usize::try_from(at).unwrap_or(usize::MAX)) else {
    return raw::OK;
  };
  slot_of_value(value, tag, out);
  raw::OK
}

unsafe extern "C" fn obj_new(_env: *mut Env) -> Value {
  push(ValueOf::Obj(BTreeMap::new()))
}

unsafe extern "C" fn obj_set(_env: *mut Env, obj: Value, key: u32, value: *const Slot) -> Status {
  let value = from_slot(unsafe { &*value });
  let mut state = lock_state();
  let Some(at) = obj.checked_sub(1) else {
    return raw::ERR_ARG;
  };
  let Some(Some(ValueOf::Obj(map))) = state.value_li.get_mut(at) else {
    return raw::ERR_ARG;
  };
  map.insert(key, value);
  raw::OK
}

unsafe extern "C" fn arr_new(_env: *mut Env, len: u32) -> Value {
  let items = vec![None; usize::try_from(len).unwrap_or(usize::MAX)];
  push(ValueOf::Arr(items))
}

unsafe extern "C" fn arr_set(_env: *mut Env, arr: Value, at: u32, value: *const Slot) -> Status {
  let value = from_slot(unsafe { &*value });
  let mut state = lock_state();
  let Some(at_of_value) = arr.checked_sub(1) else {
    return raw::ERR_ARG;
  };
  let Some(Some(ValueOf::Arr(items))) = state.value_li.get_mut(at_of_value) else {
    return raw::ERR_ARG;
  };
  let at = usize::try_from(at).unwrap_or(usize::MAX);
  if items.len() <= at {
    items.resize(at + 1, None);
  }
  items[at] = Some(value);
  raw::OK
}

/// A borrow of a wrapper the host lends for the call: the ledger the host
/// gives back when the entry returns.
unsafe extern "C" fn borrow(
  _env: *mut Env,
  value: Value,
  type_id: *const c_void,
  exclusive: i32,
  out: *mut *mut c_void,
) -> Status {
  let Some(ValueOf::Res(at)) = value_of(value) else {
    return raw::ERR_ARG;
  };
  let mut state = lock_state();
  let Some(held) = state.res_li.get_mut(at) else {
    return raw::ERR_ARG;
  };
  if held.type_id != type_id as usize {
    return raw::ERR_ARG;
  }
  if held.taken {
    return raw::ERR_CLOSED;
  }
  let (ptr, was_exclusive) = if exclusive != 0 {
    if held.exclusive || held.shared != 0 {
      return raw::ERR_BORROW;
    }
    held.exclusive = true;
    (held.ptr, true)
  } else {
    if held.exclusive {
      return raw::ERR_BORROW;
    }
    held.shared += 1;
    (held.ptr, false)
  };
  state.borrow_li.push((at, was_exclusive));
  unsafe { *out = ptr as *mut c_void };
  raw::OK
}

/// The borrows of the call the host gives back when the entry returns.
fn release_borrows(mark: usize) {
  let mut state = lock_state();
  while state.borrow_li.len() > mark {
    let (at, exclusive) = state.borrow_li.pop().expect("a borrow");
    let held = &mut state.res_li[at];
    if exclusive {
      held.exclusive = false;
    } else {
      held.shared -= 1;
    }
  }
}

unsafe extern "C" fn attach_stub(
  _env: *mut Env,
  _obj: Value,
  _key: u32,
  _value: *const Slot,
) -> Status {
  raw::OK
}

unsafe extern "C" fn attached_stub(
  _env: *mut Env,
  _obj: Value,
  _key: u32,
  out: *mut Slot,
) -> Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  raw::OK
}

unsafe extern "C" fn weak_stub(_env: *mut Env, _value: *const Slot) -> raw::Handle {
  0
}

unsafe extern "C" fn weak_get_stub(_env: *mut Env, _handle: raw::Handle, out: *mut Slot) -> Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  raw::ERR_CLOSED
}

unsafe extern "C" fn fn_stub(
  _env: *mut Env,
  _desc: *const raw::ClosureDesc,
  out: *mut Slot,
) -> Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  raw::ERR_ARG
}

unsafe extern "C" fn token_stub(
  _env: *mut Env,
  _token: u64,
  _len: usize,
  _out: *mut Slot,
) -> Status {
  raw::ERR_ARG
}

unsafe extern "C" fn token_drop_stub(_env: *mut Env, _token: u64) {}

unsafe extern "C" fn alloc_stub(
  _env: *mut Env,
  _len: usize,
  data: *mut *mut u8,
  token: *mut u64,
) -> Status {
  unsafe {
    *data = ptr::null_mut();
    *token = 0;
  }
  raw::ERR_ARG
}

unsafe extern "C" fn buf_new_stub(
  _env: *mut Env,
  _data: *const u8,
  _len: usize,
  out: *mut Slot,
) -> Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  raw::ERR_ARG
}

unsafe extern "C" fn spawn_blocking_stub(
  _env: *mut Env,
  _desc: *const raw::BlockingDesc,
) -> Status {
  raw::ERR_ARG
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
  let text = |ptr: *const c_char, len: usize| {
    if ptr.is_null() {
      return String::new();
    }
    let bytes = unsafe { slice::from_raw_parts(ptr.cast::<u8>(), len) };
    String::from_utf8_lossy(bytes).into_owned()
  };
  lock_state().thrown = Some(Thrown {
    kind,
    message: text(message, message_len),
  });
}

/// The handle of a slot of the table, the generation above the slot: a slot
/// a handle lets go is closed for the handles of before.
const fn handle_of(at: usize, generation: u32) -> raw::Handle {
  ((generation as u64) << 32) | (at as u64 + 1)
}

/// The slot and the generation a handle names.
fn slot_of(handle: raw::Handle) -> Option<(usize, u32)> {
  let low = (handle as usize) & 0xffff_ffff;
  if low == 0 {
    return None;
  }
  Some((low - 1, (handle >> 32) as u32))
}

/// The wrapper of a resource of the type the plugin registered, as `own_new`
/// answers it.
unsafe extern "C" fn own_new(
  _env: *mut Env,
  type_id: *const c_void,
  data: *mut c_void,
  _external_size: usize,
  out: *mut Slot,
) -> Status {
  let mut state = lock_state();
  let Some(kind) = state
    .obj_li
    .iter()
    .find(|entry| entry.type_id == type_id as usize)
    .map(|entry| entry.drop)
  else {
    return raw::ERR_ARG;
  };
  let at = state.res_li.len();
  state.res_li.push(Held {
    type_id: type_id as usize,
    ptr: data as usize,
    drop: kind,
    taken: false,
    shared: 0,
    exclusive: false,
  });
  state.value_li.push(Some(ValueOf::Res(at)));
  let word = state.value_li.len() as Value;
  unsafe { *out = value_slot(word) };
  raw::OK
}

/// The box of a wrapper the plugin takes back, which closes the wrapper.
unsafe extern "C" fn own_take(
  _env: *mut Env,
  value: Value,
  type_id: *const c_void,
  out: *mut *mut c_void,
) -> Status {
  let Some(ValueOf::Res(at)) = value_of(value) else {
    return raw::ERR_ARG;
  };
  let mut state = lock_state();
  let Some(held) = state.res_li.get_mut(at) else {
    return raw::ERR_ARG;
  };
  if held.type_id != type_id as usize {
    return raw::ERR_ARG;
  }
  if held.taken {
    return raw::ERR_CLOSED;
  }
  held.taken = true;
  unsafe { *out = held.ptr as *mut c_void };
  raw::OK
}

unsafe extern "C" fn keep(_env: *mut Env, value: *const Slot) -> raw::Handle {
  let value = from_slot(unsafe { &*value });
  let mut state = lock_state();
  let at = if let Some(at) = state.free_li.pop() {
    let entry = &mut state.handle_li[at];
    entry.generation = entry.generation % u32::MAX + 1;
    at
  } else {
    state.handle_li.push(Kept {
      generation: 1,
      value: None,
      used: false,
    });
    state.handle_li.len() - 1
  };
  let entry = &mut state.handle_li[at];
  entry.used = true;
  entry.value = Some(value);
  handle_of(at, entry.generation)
}

unsafe extern "C" fn kept(_env: *mut Env, handle: raw::Handle, out: *mut Slot) -> Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  let Some((at, generation)) = slot_of(handle) else {
    return raw::ERR_CLOSED;
  };
  let value = {
    let state = lock_state();
    let Some(entry) = state.handle_li.get(at) else {
      return raw::ERR_CLOSED;
    };
    if !entry.used || entry.generation != generation {
      return raw::ERR_CLOSED;
    }
    entry.value.clone()
  };
  let Some(value) = value else {
    return raw::ERR_CLOSED;
  };
  *out = value_slot(push(value));
  raw::OK
}

unsafe extern "C" fn drop_keep(_env: *mut Env, handle: raw::Handle) {
  let Some((at, generation)) = slot_of(handle) else {
    return;
  };
  let mut state = lock_state();
  let Some(entry) = state.handle_li.get_mut(at) else {
    return;
  };
  if !entry.used || entry.generation != generation {
    return;
  }
  entry.used = false;
  entry.value = None;
  state.free_li.push(at);
}

// The group of the identity and of the UI thread (1302).

/// The identity of the caller of the tests.
const CALLER_ORIGIN: &[u8] = b"https://test";

unsafe extern "C" fn caller_get(_env: *mut Env, out: *mut raw::Caller) -> Status {
  let origin = retain_message(String::from_utf8_lossy(CALLER_ORIGIN).into_owned());
  let caller = raw::Caller {
    abi_version: raw::ABI_VERSION,
    struct_size: size_of::<raw::Caller>() as u32,
    kind: raw::CALLER_PAGE,
    window_id: 1,
    context: 7,
    token_hi: 11,
    token_lo: 12,
    origin,
  };
  unsafe { *out = caller };
  raw::OK
}

unsafe extern "C" fn ui_post(
  _env: *mut Env,
  _caller: *const raw::Caller,
  task: *const raw::UiTask,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> Status {
  if task.is_null() || out_token.is_null() {
    return raw::ERR_ARG;
  }
  let task = unsafe { *task };
  let token = start_op("ui_post", waker_of(call));
  let mut state = lock_state();
  let ui = state.ui_li.len();
  state.ui_li.push(FakeUi {
    token,
    run: task.run,
    drop: task.drop,
    data: task.data as usize,
    cancelled: false,
  });
  if let Some(call) = state
    .call_li
    .iter_mut()
    .flatten()
    .find(|call| call.id == token)
  {
    call.ui = Some(ui);
  }
  unsafe { *out_token = token };
  raw::OK
}

/// Holds the waker of an operation and answers its token.
fn start_op(op: &str, waker: Waker) -> u64 {
  let mut state = lock_state();
  state.next_call_id += 1;
  let id = state.next_call_id;
  state.op_li.push(op.to_owned());
  state.call_li.push(Some(FakeCall {
    id,
    done: false,
    waker: (waker.ctx != 0).then_some(waker),
    status: raw::OK,
    ui: None,
  }));
  id
}

fn waker_of(call: *const raw::Call) -> Waker {
  if call.is_null() {
    return Waker { ctx: 0, wake: None };
  }
  unsafe { (*call).waker }
}

unsafe extern "C" fn call_take(
  _env: *mut Env,
  token: raw::CallToken,
  out: *mut raw::CallResult,
) -> Status {
  let out = unsafe { &mut *out };
  let Some(at) = lock_state()
    .call_li
    .iter()
    .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
  else {
    return raw::ERR_CLOSED;
  };
  let mut state = lock_state();
  let Some(call) = state.call_li[at].as_mut() else {
    return raw::ERR_CLOSED;
  };
  if !call.done {
    return raw::PENDING;
  }
  let call = state.call_li[at].take().expect("the call");
  *out = raw::CallResult {
    abi_version: raw::ABI_VERSION,
    struct_size: size_of::<raw::CallResult>() as u32,
    status: call.status,
    code: 0,
    window_id: 0,
    generation: 1,
    cap: 0,
    subscription: 0,
    state: raw::WindowState::default(),
    message: Str {
      data: ptr::null(),
      len: 0,
    },
  };
  raw::OK
}

unsafe extern "C" fn call_cancel(_env: *mut Env, token: raw::CallToken) {
  let mut state = lock_state();
  let Some(at) = state
    .call_li
    .iter()
    .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
  else {
    return;
  };
  let Some(call) = state.call_li[at].as_mut() else {
    return;
  };
  if call.done {
    return;
  }
  call.done = true;
  call.waker = None;
  // A task that never ran frees its block on this thread, as the host does.
  let Some(ui) = call.ui else {
    return;
  };
  let Some(task) = state.ui_li.get_mut(ui) else {
    return;
  };
  task.cancelled = true;
  let Some(drop_fn) = task.drop.take() else {
    return;
  };
  let data = task.data;
  drop(state);
  // SAFETY: the host drops the block of the plugin once, here where it
  // never ran.
  unsafe { drop_fn(data as *mut c_void) };
}

/// Runs the tasks the plugin posted for the UI thread, each once: the run,
/// the drop, then the completion of its call. The closures of the plugin
/// stand down under the flag of the tests, and the call settles as it would
/// on a real UI thread.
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

/// Completes the call `token` with `status`, as the UI thread does.
fn complete_call(token: u64, status: Status) {
  let waker = {
    let mut state = lock_state();
    let Some(at) = state
      .call_li
      .iter()
      .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
    else {
      return;
    };
    let Some(call) = state.call_li[at].as_mut() else {
      return;
    };
    assert!(!call.done, "the call is pending");
    call.status = status;
    call.done = true;
    call.waker.take()
  };
  if let Some(waker) = waker
    && let Some(wake) = waker.wake
  {
    unsafe { wake(waker.ctx) };
  }
}

// The group of the callbacks and of the channels (0308). A call of a
// function of the page the tests never run: the plugin of the tray calls no
// function of the page, and the fake answers the error of an argument to it.

unsafe extern "C" fn value_call(
  _env: *mut Env,
  _fn_slot: *const Slot,
  _recv: *const Slot,
  _arg_li: *const Slot,
  _argc: u32,
  _ret_tag: Tag,
  _ret: *mut Slot,
  _thrown_message: *mut Str,
) -> Status {
  raw::ERR_ARG
}

unsafe extern "C" fn channel_new(_env: *mut Env, fn_slot: *const Slot, out_id: *mut u64) -> Status {
  if fn_slot.is_null() || out_id.is_null() {
    return raw::ERR_ARG;
  }
  let slot = unsafe { &*fn_slot };
  let word = match slot.tag {
    raw::TAG_FN | raw::TAG_VALUE => unsafe { slot.u.val },
    _ => return raw::ERR_ARG,
  };
  if !matches!(value_of(word), Some(ValueOf::Fn)) {
    // The host refuses a function that is gone.
    lock_state().thrown = Some(Thrown {
      kind: raw::ERR_KIND_TYPE,
      message: "wants function, got value".to_owned(),
    });
    return raw::THROW;
  }
  let mut state = lock_state();
  state.next_channel_id += 1;
  let id = state.next_channel_id;
  state.channel_li.push(FakeChannel { id, closed: false });
  unsafe { *out_id = id };
  raw::OK
}

unsafe extern "C" fn channel_call(
  _id: u64,
  _desc: *const raw::ChannelDesc,
  _waker: Waker,
) -> Status {
  raw::ERR_ARG
}

unsafe extern "C" fn channel_emit(_id: u64, _desc: *const raw::ChannelDesc) -> Status {
  raw::ERR_ARG
}

unsafe extern "C" fn channel_drop(id: u64) {
  let mut state = lock_state();
  for channel in &mut state.channel_li {
    if channel.id == id {
      channel.closed = true;
    }
  }
}

// The group of the bytes (0305): the pin of a value of JS, for a
// `PinnedBuf` that carries the bytes of the page across the round of the
// UI thread.

/// The life of the bytes of the context, as the host of the tests keeps it.
struct FakeLive {
  refs: AtomicUsize,
  alive: AtomicBool,
}

unsafe extern "C" fn buf_pin(
  _env: *mut Env,
  value: Value,
  data: *mut *const u8,
  len: *mut usize,
  pin: *mut raw::BufPin,
) -> Status {
  if data.is_null() || len.is_null() || pin.is_null() {
    return raw::ERR_ARG;
  }
  let Some(ValueOf::Buf(at)) = value_of(value) else {
    return raw::ERR_ARG;
  };
  let mut state = lock_state();
  let Some(bytes) = state.buf_li.get(at) else {
    return raw::ERR_ARG;
  };
  let first = if bytes.is_empty() {
    ptr::null()
  } else {
    bytes.as_ptr()
  };
  let size = bytes.len();
  state.pin_li.push(Some(at));
  let id = state.pin_li.len() as raw::BufPin;
  unsafe {
    *data = first;
    *len = size;
    *pin = id;
  }
  raw::OK
}

unsafe extern "C" fn buf_unpin(_env: *mut Env, pin: raw::BufPin) {
  let mut state = lock_state();
  let Some(at) = (pin as usize).checked_sub(1) else {
    return;
  };
  if let Some(entry) = state.pin_li.get_mut(at) {
    *entry = None;
  }
}

unsafe extern "C" fn buf_live(_env: *mut Env) -> *mut raw::BufLive {
  let live = lock_state().live;
  if live == 0 {
    return ptr::null_mut();
  }
  // SAFETY: the block is the one the host of the tests made, and it lives
  // until the last reference goes.
  let block = unsafe { &*(live as *const FakeLive) };
  block.refs.fetch_add(1, Ordering::SeqCst);
  live as *mut raw::BufLive
}

unsafe extern "C" fn buf_live_release(live: *mut raw::BufLive) {
  if live.is_null() {
    return;
  }
  // SAFETY: the block is the one `buf_live` handed over, and this releases
  // one reference to it.
  let block = unsafe { &*(live as *const FakeLive) };
  if block.refs.fetch_sub(1, Ordering::SeqCst) == 1 {
    // SAFETY: no reference is left, and the block came from `Box::into_raw`.
    unsafe { drop(Box::from_raw(live as *mut FakeLive)) };
  }
}

unsafe extern "C" fn buf_live_alive(live: *const raw::BufLive) -> i32 {
  if live.is_null() {
    return 0;
  }
  // SAFETY: the block is the one `buf_live` handed over, and the flag is
  // read as long as the caller holds a reference.
  let block = unsafe { &*(live as *const FakeLive) };
  i32::from(block.alive.load(Ordering::SeqCst))
}

/// The wake of a future of the plugin (0306): the id of the future waits in
/// the list the test drains, as the host posts one poll of it.
unsafe extern "C" fn wake_waker(ctx: u64) {
  lock_state().wake_li.push(ctx);
}

/// What the fake host makes of a value for a slot of `tag`.
fn to_slot(value: &ValueOf, tag: Tag, out: &mut Slot) {
  match (value, tag) {
    (ValueOf::Bool(value), raw::TAG_BOOL) => {
      out.tag = raw::TAG_BOOL;
      out.u.b = i32::from(*value);
    }
    (ValueOf::I32(value), raw::TAG_I32) => {
      out.tag = raw::TAG_I32;
      out.u.i32 = *value;
    }
    (ValueOf::U32(value), raw::TAG_U32) => {
      out.tag = raw::TAG_U32;
      out.u.u32 = *value;
    }
    (ValueOf::F64(value), raw::TAG_F64) => {
      out.tag = raw::TAG_F64;
      out.u.f64 = *value;
    }
    (ValueOf::U64(value), raw::TAG_U64) => {
      out.tag = raw::TAG_U64;
      out.u.u64 = *value;
    }
    (ValueOf::Str(value), raw::TAG_STR) => {
      let slot = retain_message(value.clone());
      out.tag = raw::TAG_STR;
      out.u.str = slot;
    }
    _ => out.tag = raw::TAG_NONE,
  }
}

/// What the fake host keeps of a slot.
fn from_slot(slot: &Slot) -> ValueOf {
  match slot.tag {
    raw::TAG_BOOL => ValueOf::Bool(unsafe { slot.u.b != 0 }),
    raw::TAG_I32 => ValueOf::I32(unsafe { slot.u.i32 }),
    raw::TAG_U32 => ValueOf::U32(unsafe { slot.u.u32 }),
    raw::TAG_F64 => ValueOf::F64(unsafe { slot.u.f64 }),
    raw::TAG_U64 => ValueOf::U64(unsafe { slot.u.u64 }),
    raw::TAG_STR => {
      let (data, len) = unsafe { (slot.u.str.data, slot.u.str.len) };
      if data.is_null() {
        return ValueOf::Str(String::new());
      }
      let bytes = unsafe { slice::from_raw_parts(data.cast::<u8>(), len) };
      ValueOf::Str(String::from_utf8_lossy(bytes).into_owned())
    }
    raw::TAG_VALUE => value_of(unsafe { slot.u.val }).unwrap_or(ValueOf::None),
    _ => ValueOf::None,
  }
}

// The slots of the values of the tests.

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

pub fn u64_slot(value: u64) -> Slot {
  Slot {
    tag: raw::TAG_U64,
    u: SlotU { u64: value },
  }
}

pub fn value_slot(word: Value) -> Slot {
  Slot {
    tag: raw::TAG_VALUE,
    u: SlotU { val: word },
  }
}

/// The slot of the wrapper of a resource, as an argument of `TAG_RES`.
pub fn res_slot(word: Value) -> Slot {
  Slot {
    tag: raw::TAG_RES,
    u: SlotU { val: word },
  }
}

/// An object of the page, as the pairs of key and value make it.
pub fn obj_of(pair_li: impl IntoIterator<Item = (&'static str, ValueOf)>) -> ValueOf {
  let mut map = BTreeMap::new();
  for (key, value) in pair_li {
    map.insert(key_id(key), value);
  }
  ValueOf::Obj(map)
}

/// An array of the page, as the values make it.
pub fn arr_of(item_li: Vec<Option<ValueOf>>) -> Slot {
  value_slot(push(ValueOf::Arr(item_li)))
}

/// A function of the page, for the arguments of `TAG_FN`.
pub fn fn_slot() -> Slot {
  Slot {
    tag: raw::TAG_FN,
    u: SlotU {
      val: push(ValueOf::Fn),
    },
  }
}

/// The word of the wrapper `at` of a resource.
#[allow(dead_code)]
pub fn res_word(at: usize) -> Value {
  let mut state = lock_state();
  state.value_li.push(Some(ValueOf::Res(at)));
  state.value_li.len() as Value
}

/// A buffer of the host, and the word of the value of JS that names it.
pub fn buf_of(bytes: &[u8]) -> (usize, Value) {
  let mut state = lock_state();
  state.buf_li.push(bytes.to_vec());
  let at = state.buf_li.len() - 1;
  state.value_li.push(Some(ValueOf::Buf(at)));
  let word = state.value_li.len() as Value;
  (at, word)
}

/// The slot of a buffer of the host, as a value of the call: the bytes of
/// the page cross as the value the host pins.
pub fn buf_slot(bytes: &[u8]) -> Slot {
  let (_, word) = buf_of(bytes);
  value_slot(word)
}

/// The value of the table of the host, for a probe of a test.
pub fn value_of_test(word: Value) -> Option<ValueOf> {
  value_of(word)
}

/// The env of a call of the tests. The host calls ignore it.
pub fn env_of_test() -> *mut Env {
  ptr::NonNull::<Env>::dangling().as_ptr()
}

/// Runs the entry of `desc` with `arg_li` and answers its status and slot.
/// The plugin of the tray takes no borrow, so the host of the tests gives
/// nothing back when the call ends.
pub fn call(desc: &FnDesc, arg_li: &[Slot]) -> (Status, Slot) {
  install();
  register_plugin();
  lock_state().thrown = None;
  let mut ret = none_slot();
  let entry = desc.entry.expect("the slow entry");
  // SAFETY: the slots live for the call, and the entry only reads them.
  let status = unsafe {
    entry(
      env_of_test(),
      arg_li.as_ptr(),
      u32::try_from(arg_li.len()).unwrap_or(u32::MAX),
      &mut ret,
    )
  };
  (status, ret)
}

/// The record of one promise of an async entry of the plugin (0306).
#[derive(Clone, Copy)]
pub struct PromiseAt {
  pub at: usize,
}

/// Runs an async entry as the host does: it makes the promise, records the
/// future, and polls it at once.
pub fn call_future(desc: &FnDesc, arg_li: &[Slot]) -> PromiseAt {
  let (status, ret) = call(desc, arg_li);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_FUTURE, "the entry answers a future");
  let head = unsafe { ret.u.fut };
  assert!(!head.is_null(), "the entry names a future");
  let future = unsafe { *head };
  let at = {
    let mut state = lock_state();
    let id = {
      state.next_future_id += 1;
      state.next_future_id
    };
    let at = state.future_li.len();
    state.future_li.push(Some(FakeFuture {
      id,
      poll: future.poll,
      drop: future.drop,
      data: future.data as usize,
      promise: Promise::Pending,
      finished: false,
    }));
    at
  };
  poll_future_at(at);
  PromiseAt { at }
}

/// One poll of the future `at`, then the settle of its promise where the
/// poll is done: the drop of the head runs once, with the slot of the
/// record.
pub fn poll_future_at(at: usize) {
  let (id, poll, data) = {
    let state = lock_state();
    let Some(Some(entry)) = state
      .future_li
      .get(at)
      .filter(|entry| entry.as_ref().is_some_and(|entry| !entry.finished))
    else {
      return;
    };
    (entry.id, entry.poll, entry.data)
  };
  let poll = poll.expect("the poll of the future");
  let mut ret = none_slot();
  // SAFETY: the head and the data live until the drop below.
  let status = unsafe {
    poll(
      env_of_test(),
      data as *mut c_void,
      Waker {
        ctx: id,
        wake: Some(wake_waker),
      },
      &mut ret,
    )
  };
  {
    let mut state = lock_state();
    let thrown = state.thrown.clone();
    let Some(Some(entry)) = state.future_li.get_mut(at) else {
      return;
    };
    if entry.finished {
      return;
    }
    match status {
      raw::OK => {
        let bits = match ret.tag {
          raw::TAG_BOOL => u64::from(unsafe { ret.u.b } != 0),
          raw::TAG_U32 => u64::from(unsafe { ret.u.u32 }),
          raw::TAG_U64 => unsafe { ret.u.u64 },
          raw::TAG_VALUE => (unsafe { ret.u.val }) as u64,
          _ => 0,
        };
        entry.promise = Promise::Settled { tag: ret.tag, bits };
      }
      raw::THROW => {
        entry.promise = Promise::Rejected(thrown.expect("the future throws"));
      }
      raw::PENDING => match thrown {
        // A poll that left an exception on the env rejects the promise, as
        // the host of a real context does (0306).
        Some(thrown) => entry.promise = Promise::Rejected(thrown),
        None => return,
      },
      other => panic!("the poll answers {other}"),
    }
  }
  finish_future(at);
}

/// The waker ids the host fired since the last drain, and one poll of the
/// future of each id, as the host of a real context does.
pub fn drain_wakes() -> usize {
  let id_li = take(&mut lock_state().wake_li);
  let mut polled = 0;
  for id in id_li {
    let at = lock_state()
      .future_li
      .iter()
      .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == id));
    if let Some(at) = at {
      poll_future_at(at);
      polled += 1;
    }
  }
  polled
}

/// The promise of the future `at`.
pub fn promise_of(at: usize) -> Promise {
  lock_state()
    .future_li
    .get(at)
    .and_then(|entry| entry.as_ref())
    .map(|entry| entry.promise.clone())
    .expect("the future of the test")
}

/// The head of the future `at` goes, as the host does once the promise
/// settled.
fn finish_future(at: usize) {
  let (data, drop) = {
    let mut state = lock_state();
    let Some(Some(entry)) = state.future_li.get_mut(at) else {
      return;
    };
    if entry.finished {
      return;
    }
    entry.finished = true;
    (entry.data, entry.drop)
  };
  if let Some(drop_fn) = drop {
    unsafe { drop_fn(data as *mut c_void) };
  }
}

/// Drops the wrapper `at` the way V8 does once no reference to it is left:
/// the host calls the drop of the type, once.
pub fn finalize_res(at: usize) {
  let (ptr, drop) = {
    let mut state = lock_state();
    let held = &mut state.res_li[at];
    if held.taken {
      return;
    }
    held.taken = true;
    (held.ptr, held.drop)
  };
  if let Some(drop_fn) = drop {
    unsafe { drop_fn(ptr as *mut c_void) };
  }
}

/// Calls the method `name` of the resource on `arg_li`, as the host does:
/// the borrows of the call go back when it ends.
pub fn call_method(entry: raw::Entry, arg_li: &[Slot]) -> (Status, Slot) {
  let mark = lock_state().borrow_li.len();
  let (status, ret) = call_unreleased_of(entry, arg_li);
  release_borrows(mark);
  (status, ret)
}

/// The call of one entry the tests name, without the release of the borrows.
fn call_unreleased_of(entry: raw::Entry, arg_li: &[Slot]) -> (Status, Slot) {
  lock_state().thrown = None;
  let mut ret = none_slot();
  // SAFETY: the slots live for the call, and the entry only reads them.
  let status = unsafe {
    entry(
      env_of_test(),
      arg_li.as_ptr(),
      u32::try_from(arg_li.len()).unwrap_or(u32::MAX),
      &mut ret,
    )
  };
  (status, ret)
}

/// The entry of the method `name` of the resource of the plugin (0308).
pub fn method_entry(name: &str) -> raw::Entry {
  install();
  register_plugin();
  let desc_li = __web0_method_li();
  for (_, desc) in &desc_li {
    let text = unsafe { CStr::from_ptr(desc.name) };
    if text.to_bytes() == name.as_bytes() {
      return desc.entry.expect("the entry of the method");
    }
  }
  panic!("the method {name} is not one of the plugin");
}

/// The table of the host of the tests, installed once for the process. The
/// flag it names tells the AppKit side of the plugin to stand down: a test
/// makes no icon of its own.
pub fn install_test() -> &'static Host {
  // SAFETY: no other thread of the test reads or writes the environment.
  unsafe { set_var("WEB0_TRAY_TEST_NO_UI", "1") };
  install()
}

/// The table of the host of the tests, installed once for the process.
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
      attach: Some(attach_stub),
      attached: Some(attached_stub),
      keep: Some(keep),
      kept: Some(kept),
      drop_keep: Some(drop_keep),
      weak_ref: Some(weak_stub),
      weak_get: Some(weak_get_stub),
      drop_weak: Some(drop_keep),
      create_fn: Some(fn_stub),
      buf_alloc: Some(alloc_stub),
      buf_commit: Some(token_stub),
      buf_abort: Some(token_drop_stub),
      buf_new: Some(buf_new_stub),
      buf_pin: Some(buf_pin),
      buf_unpin: Some(buf_unpin),
      buf_live: Some(buf_live),
      buf_live_release: Some(buf_live_release),
      buf_live_alive: Some(buf_live_alive),
      spawn_blocking: Some(spawn_blocking_stub),
      caller_get: Some(caller_get),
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
      ui_post: Some(ui_post),
      call_take: Some(call_take),
      call_cancel: Some(call_cancel),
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
    let live = Box::into_raw(Box::new(FakeLive {
      refs: AtomicUsize::new(1),
      alive: AtomicBool::new(true),
    }));
    lock_state().live = live as usize;
    let host: &'static Host = Box::leak(Box::new(host));
    // SAFETY: the table lives for the process.
    unsafe { entry::set_host(host) };
    host
  })
}

/// Registers the plugin with the host of the tests, once: the resource of
/// the tray needs its type in the table of the host, and the tests the
/// names of its functions.
pub fn register_test() {
  register_plugin()
}

/// Registers the plugin with the host of the tests, once.
fn register_plugin() {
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
    // SAFETY: the host table is the one of the tests, and the table is
    // local.
    assert_eq!(
      unsafe { web0_plugin_tray::web0_plugin_main(host, &mut plugin) },
      raw::OK
    );
    let register_fn = plugin.register_fn.expect("the registration");
    // SAFETY: the registration only hands the descriptors over.
    assert_eq!(unsafe { register_fn(host) }, raw::OK);
  });
}
