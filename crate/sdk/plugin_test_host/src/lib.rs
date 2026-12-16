//! The host of the tests, shared by the crates that test their SDK bindings:
//! the `Host` table of the ABI, the values it keeps, the window operations,
//! the callbacks and the buffer life. One implementation, so a test crate
//! names the host instead of writing one.

pub mod buffer;
pub mod channel;
pub mod future;
pub mod handle;
pub mod state;
pub mod value;
pub mod window;

use core::{ffi::c_void, mem::size_of, ptr};
use std::sync::{OnceLock, atomic::AtomicU32};

use web0_plugin::{
  entry,
  raw::{self, Env, Host},
};

use crate::{
  buffer::{
    buf_abort, buf_alloc, buf_commit, buf_live, buf_live_alive, buf_live_release, buf_new, buf_pin,
    buf_unpin, keep_alive_add, keep_alive_release,
  },
  channel::{add_fn, add_method, channel_call, channel_drop, channel_emit, channel_new},
  future::spawn_blocking,
  handle::{
    add_obj, attach, attached, borrow, create_fn, drop_keep, drop_weak, keep, kept, own_new,
    own_take, weak_get, weak_ref,
  },
  state::{FakeLive, lock_state},
  value::{
    arr_get, arr_get_batch, arr_new, arr_set, arr_set_batch, key_intern, obj_get, obj_new, obj_set,
    throw_error, value_call,
  },
  window::{call_cancel, call_take, caller_get, ui_post, window_cap, window_op},
};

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
      arr_get_batch: Some(arr_get_batch),
      arr_set_batch: Some(arr_set_batch),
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
      window_op: Some(window_op),
      ui_post: Some(ui_post),
      call_take: Some(call_take),
      call_cancel: Some(call_cancel),
      value_call: Some(value_call),
      channel_new: Some(channel_new),
      channel_call: Some(channel_call),
      channel_emit: Some(channel_emit),
      channel_drop: Some(channel_drop),
      add_method: Some(add_method),
      fast_env_of: Some(fast_env_of),
      keep_alive_add: Some(keep_alive_add),
      keep_alive_release: Some(keep_alive_release),
    };
    let live = Box::into_raw(Box::new(FakeLive {
      refs: AtomicU32::new(1),
      alive: AtomicU32::new(1),
    }));
    lock_state().live = Some(live as usize);
    let host: &'static Host = Box::leak(Box::new(host));
    // SAFETY: the table lives for the process.
    unsafe { entry::set_host(host) };
    host
  })
}

/// The env of a call of the tests. The host calls ignore it.
pub fn env() -> *mut Env {
  ptr::NonNull::<Env>::dangling().as_ptr()
}
