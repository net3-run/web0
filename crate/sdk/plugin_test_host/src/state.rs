//! The state of the fake host: the records it keeps, and the locks the tests
//! take of it.

use core::ptr;
use std::{
  collections::BTreeMap,
  sync::{Mutex, MutexGuard, OnceLock, atomic::AtomicU32},
  thread::JoinHandle,
};

use web0_plugin::raw::{self, Slot, Tag};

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
/// value of the plugin holds a reference, and the close marks it dead. The two
/// words are the ones of `web0_pl_buf_live`, which the SDK reads in place.
pub struct FakeLive {
  pub refs: AtomicU32,
  pub alive: AtomicU32,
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
  // The checks of the life of the bytes the SDK made through the table: the
  // inline read of 2303 makes none.
  pub live_alive_calls: usize,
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
  /// The calls of `caller_get` since the last reset: a window operation reads
  /// the identity of its context itself.
  pub caller_gets: usize,
  /// The keep-alive demands of the one context (2003), and the global edge the
  /// host answered.
  pub keep_alive: u32,
  pub keep_alive_any: bool,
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

/// The bytes of a buffer of the table, null for an empty one.
pub(crate) fn buf_bytes(buf: &HostBuf) -> (*const u8, usize) {
  if buf.bytes.is_empty() {
    (ptr::null(), 0)
  } else {
    (buf.bytes.as_ptr(), buf.bytes.len())
  }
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
