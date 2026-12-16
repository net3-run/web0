//! The window group of the fake host: the window operations, the tasks of the
//! UI thread, and the calls the UI thread completes.

use core::{ffi::c_void, mem::size_of, ptr};
use std::{cell::RefCell, mem::take, slice::from_raw_parts};

use web0_plugin::raw::{self, Env};

use crate::{
  env,
  state::{CallState, FakeCall, FakeResult, FakeSub, FakeUi, lock_state},
};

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
  lock_state().caller_gets += 1;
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

/// The one entry of the window operations of the tests: the kind names what
/// the call asks, and the fake host records it for the test to read back.
/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn window_op(
  _env: *mut Env,
  op: *const raw::WindowOp,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  if op.is_null() || out_token.is_null() {
    return raw::ERR_ARG;
  }
  // SAFETY: the plugin lends the operation for the call.
  let op = unsafe { *op };
  let name = match op.kind {
    raw::WIN_CREATE => "create",
    raw::WIN_CLOSE => "close",
    raw::WIN_SHOW => "show",
    raw::WIN_HIDE => "hide",
    raw::WIN_BOUNDS_GET => "bounds_get",
    raw::WIN_BOUNDS_SET => "bounds_set",
    raw::WIN_MOVE => "move",
    raw::WIN_DRAG => "drag",
    raw::WIN_IGNORE_MOUSE => "ignore_mouse",
    raw::WIN_SHAPE_SET => "shape_set",
    raw::WIN_ON => {
      return unsafe { window_subscribe(&op) };
    }
    raw::WIN_OFF => {
      return unsafe { window_unsubscribe(&op) };
    }
    raw::WIN_TITLE_GET => "title_get",
    raw::WIN_TITLE_SET => "title_set",
    raw::WIN_FOCUS => "focus",
    raw::WIN_MINIMIZE => "minimize",
    raw::WIN_MAXIMIZE => "maximize",
    raw::WIN_RESTORE => "restore",
    raw::WIN_SET => "set",
    _ => return raw::ERR_ARG,
  };
  // What the ask of the test named, for the test to read back.
  match op.kind {
    raw::WIN_CREATE => {
      // SAFETY: the plugin lends the options for the call.
      if let Some(ask) = unsafe { op.u.options.as_ref() } {
        let mut state = lock_state();
        state.create_mode = ask.mode;
        state.create_show = ask.show;
        state.create_center = ask.center;
        state.create_parent = ask.parent;
      }
    }
    raw::WIN_TITLE_SET => {
      // SAFETY: the plugin lends the bytes of the text for the call.
      let text = unsafe { op.u.title };
      lock_state().title = text_of(text);
    }
    raw::WIN_SET => {
      // SAFETY: the plugin lends the change for the call.
      let change = unsafe { op.u.change };
      let mut state = lock_state();
      state.set_shape = (change.shape, change.shape_have);
      // SAFETY: a rectangle the change names lives for the call.
      state.set_bounds = match unsafe { change.bounds.as_ref() } {
        Some(rect) => (rect.x, rect.y, rect.width, rect.height),
        None => (0, 0, 0, 0),
      };
      // SAFETY: a title the change names lives for the call.
      if let Some(text) = unsafe { change.title.as_ref() } {
        state.title = text_of(*text);
      }
    }
    _ => {}
  }
  let token = match start_op(name, waker_of(call)) {
    Ok(token) => token,
    Err(status) => return status,
  };
  if op.kind == raw::WIN_CREATE {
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
  }
  if op.kind == raw::WIN_BOUNDS_GET {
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
  if op.kind == raw::WIN_TITLE_GET {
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
  unsafe { *out_token = token };
  raw::OK
}

/// The text of a span of the ABI, empty where it names none.
fn text_of(text: raw::Str) -> String {
  if text.data.is_null() {
    return String::new();
  }
  // SAFETY: the plugin lends the bytes for the call.
  let bytes = unsafe { from_raw_parts(text.data.cast::<u8>(), text.len) };
  String::from_utf8_lossy(bytes).into_owned()
}

/// A subscription of the test: the switch of the test may refuse it, and its
/// data stays with the plugin then.
/// # Safety
/// The op is the one of the call.
unsafe fn window_subscribe(op: &raw::WindowOp) -> raw::Status {
  // SAFETY: the plugin lends the callback and its data for the call.
  let on = unsafe { op.u.on };
  let Some(out_subscription) = (unsafe { on.out_subscription.as_mut() }) else {
    return raw::ERR_ARG;
  };
  let mut state = lock_state();
  if let Some(status) = state.next_error.take() {
    return status;
  }
  state.next_sub_id += 1;
  let id = state.next_sub_id;
  state.sub_li.push(Some(FakeSub {
    id,
    cb: on.cb,
    data: on.data as usize,
    drop: on.drop,
    dropped: 0,
    active: true,
  }));
  *out_subscription = id;
  raw::OK
}

/// The end of a subscription of the test.
/// # Safety
/// The op is the one of the call.
unsafe fn window_unsubscribe(op: &raw::WindowOp) -> raw::Status {
  // SAFETY: the plugin lends the subscription id.
  let subscription = unsafe { op.u.subscription };
  let mut state = lock_state();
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
  state.caller_gets = 0;
}
