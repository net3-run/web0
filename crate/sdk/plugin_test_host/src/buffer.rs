//! The buffers of the fake host: the allocations and the pins, and the life
//! of the bytes of the context.

use core::{ptr, slice};
use std::{
  mem::take,
  sync::atomic::{AtomicU32, Ordering},
};

use web0_plugin::raw::{self, Env, Slot, Tag};

use crate::{
  state::{Allocation, FakeLive, HostBuf, State, Value, buf_bytes, lock_state},
  value::{none_slot, push, to_slot, value_of, value_slot},
};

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
  lock_state().live_alive_calls += 1;
  block.alive.load(Ordering::SeqCst) as i32
}

/// The keep-alive of the host of the tests (2003): one context, counted as the
/// service counts it, and closed with `close_context`.
/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn keep_alive_add(_env: *mut Env) -> raw::Status {
  let mut state = lock_state();
  if !context_alive(&state) {
    return raw::ERR_CLOSED;
  }
  state.keep_alive += 1;
  state.keep_alive_any = true;
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn keep_alive_release(_env: *mut Env) -> raw::Status {
  let mut state = lock_state();
  if !context_alive(&state) {
    return raw::ERR_CLOSED;
  }
  if state.keep_alive > 0 {
    state.keep_alive -= 1;
    state.keep_alive_any = state.keep_alive > 0;
  }
  raw::OK
}

/// Whether the one context of the tests is still open: `close_context` marks
/// its life block dead.
fn context_alive(state: &State) -> bool {
  state.live.is_some_and(|live| {
    // SAFETY: the block is the one `install` made, and it lives for the
    // process.
    unsafe { &*(live as *const FakeLive) }
      .alive
      .load(Ordering::SeqCst)
      != 0
  })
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

/// The keep-alive demands the host counts, and whether the app is held.
pub fn keep_alive_count() -> u32 {
  lock_state().keep_alive
}

pub fn keep_alive_any() -> bool {
  lock_state().keep_alive_any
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
    block.alive.store(0, Ordering::SeqCst);
  }
  // The host drops the demands of the context with it.
  state.keep_alive = 0;
  state.keep_alive_any = false;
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
    refs: AtomicU32::new(1),
    alive: AtomicU32::new(1),
  }));
  lock_state().live = Some(live as usize);
}
