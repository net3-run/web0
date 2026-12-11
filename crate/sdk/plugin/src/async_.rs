//! The futures of a plugin (0306).
//!
//! An exported `async fn` answers JS with a Promise. The host polls the future
//! as soon as the entry returns, and again on the thread of the context each
//! time the waker of a pending poll fires. Work of a thread pool comes back
//! through the same waker, so a plugin brings no runtime of its own.
//!
//! The future is a block of the plugin: `data` is its address, and the host
//! frees the block exactly once, on the thread of the context, with the `drop`
//! of the head. A poll never frees it, and the host converts the value it
//! answered with after the poll returns.

use core::{
  ffi::c_void,
  future::Future,
  mem::size_of,
  pin::Pin,
  ptr,
  task::{Context as TaskContext, Poll, Waker},
};
use std::{sync::Arc, task::Wake};

use web0_plugin_sys as sys;

use crate::{
  arena,
  convert::ToJs,
  entry,
  env::{Env, enter_call, host_table},
  error::JsError,
};

/// The waker the host hands a poll: an id of the process, and the wake that may
/// fire on any thread, a task of a pool included.
struct HostWaker {
  ctx: u64,
  wake: unsafe extern "C" fn(u64),
}

impl Wake for HostWaker {
  fn wake(self: Arc<Self>) {
    self.wake_by_ref();
  }

  fn wake_by_ref(self: &Arc<Self>) {
    // SAFETY: the host handed the wake with the id, and both name the future
    // until it settles or its context closes.
    unsafe { (self.wake)(self.ctx) };
  }
}

/// The future of one call and the waker of its last poll: the host hands a
/// waker with each poll, and the clone a task of another thread took wakes the
/// context once.
struct FutureState<F> {
  future: Option<Pin<Box<F>>>,
  waker: Option<Waker>,
}

impl<F> FutureState<F> {
  /// The waker of this poll, made on the first one: a waker of the same id
  /// wakes the context whatever poll its clone belongs to.
  fn waker(&mut self, raw: sys::Waker) -> Waker {
    if let Some(waker) = &self.waker {
      return waker.clone();
    }
    let waker = match raw.wake {
      Some(wake) => Waker::from(Arc::new(HostWaker { ctx: raw.ctx, wake })),
      // A host that wakes nothing leaves the future to its polls.
      None => Waker::noop().clone(),
    };
    self.waker = Some(waker.clone());
    waker
  }
}

/// The allocation of one future: the head the host reads, and the state behind
/// it. The host frees the block with the `drop` of the head.
#[repr(C)]
struct PluginFuture<F> {
  head: sys::Future,
  state: FutureState<F>,
}

/// The poll of a future: one poll of the inner future, its value converted in
/// the scope of the host, or [sys::PENDING] with the slot untouched. The future
/// drops inside the guard of the host: a panic of its `Drop`, of the plugin
/// future or of a conversion is an exception of the promise, never an unwind
/// across the boundary of the ABI.
unsafe extern "C" fn poll<F, T>(
  raw_env: *mut sys::Env,
  data: *mut c_void,
  waker: sys::Waker,
  ret: *mut sys::Slot,
) -> sys::Status
where
  F: Future<Output = Result<T, JsError>>,
  T: ToJs,
{
  let Some(host) = host_table() else {
    return sys::ERR_ARG;
  };
  if data.is_null() || ret.is_null() {
    return sys::ERR_ARG;
  }
  // SAFETY: `data` is the block `to_slot_result` made, which the host polls and
  // frees.
  let block = unsafe { &mut *data.cast::<PluginFuture<F>>() };
  let Some(future) = block.state.future.take() else {
    // The future answered already: a second poll is a bug of the host.
    return sys::ERR_ARG;
  };
  // SAFETY: the env is the one of this poll, and it lives for the call.
  let env = unsafe { Env::from_raw(raw_env, host) };
  // A handle the future holds lets its slot go with this poll, and the bytes of
  // a value it answers live until the host reads the slot.
  let _call = enter_call(raw_env);
  let _arena = arena::enter();
  let waker = block.state.waker(waker);
  let mut future = Some(future);
  let outcome = entry::guarded(|| {
    let Some(inner) = future.as_mut() else {
      return Ok(None);
    };
    let mut context = TaskContext::from_waker(&waker);
    match inner.as_mut().poll(&mut context) {
      Poll::Pending => Ok(None),
      Poll::Ready(Ok(value)) => {
        // SAFETY: the env is the one of the poll.
        let slot = unsafe { value.to_slot(&env) };
        // The future answered: it drops here, inside the guard, where the env
        // of the poll is, so a handle it held goes with it.
        let _ = future.take();
        slot.map(Some)
      }
      Poll::Ready(Err(error)) => {
        let _ = future.take();
        Err(error)
      }
    }
  });
  match outcome {
    Ok(Ok(Some(slot))) => {
      // SAFETY: the host passes the slot of the poll.
      unsafe { *ret = slot };
      sys::OK
    }
    Ok(Ok(None)) => {
      if let Some(inner) = future.take() {
        block.state.future = Some(inner);
      }
      sys::PENDING
    }
    Ok(Err(error)) => {
      // A panic of the drop of the future past the one caught above leaves
      // nothing to free twice: the block is the one of the host still.
      if let Some(inner) = future.take() {
        let _ = entry::guarded(|| drop(inner));
      }
      if !error.is_pending() {
        env.throw(&error);
      }
      sys::THROW
    }
    Err(()) => {
      if let Some(inner) = future.take() {
        let _ = entry::guarded(|| drop(inner));
      }
      env.throw(&JsError::error("the plugin panicked"));
      sys::THROW
    }
  }
}

/// Frees the block of a future, once, on the thread of the context. It calls
/// nothing of V8 and nothing of the host: the handles and the pins a future
/// held go with the close of the context. A panic of a `Drop` of the future is
/// caught here, where it cannot unwind across the boundary of the ABI.
unsafe extern "C" fn drop_block<F>(data: *mut c_void) {
  if data.is_null() {
    return;
  }
  // SAFETY: `data` is the block `to_slot_result` made, and the host drops it
  // exactly once.
  let _ = entry::guarded(|| drop(unsafe { Box::from_raw(data.cast::<PluginFuture<F>>()) }));
}

/// The slot of a future the host polls, for a function that answers
/// `Result<T, JsError>`: the block is the one the host frees.
///
/// # Errors
///
/// An error of the plugin is the rejection of the promise, not one of the call:
/// this call makes no error of its own.
pub fn to_slot_result<F, T>(future: F) -> Result<sys::Slot, JsError>
where
  F: Future<Output = Result<T, JsError>> + 'static,
  T: ToJs,
{
  let block = Box::new(PluginFuture::<F> {
    head: sys::Future {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::Future>() as u32,
      data: ptr::null_mut(),
      poll: None,
      drop: None,
    },
    state: FutureState {
      future: Some(Box::pin(future)),
      waker: None,
    },
  });
  let data = Box::into_raw(block);
  // SAFETY: the block is alive, and this is the only reference to it.
  unsafe {
    (*data).head.data = data.cast::<c_void>();
    (*data).head.poll = Some(poll::<F, T>);
    (*data).head.drop = Some(drop_block::<F>);
  }
  let head = data.cast::<sys::Future>();
  Ok(sys::Slot {
    tag: sys::TAG_FUTURE,
    u: sys::SlotU { fut: head },
  })
}

/// The slot of a future the host polls, for a function that answers `T`.
///
/// # Errors
///
/// An error of the plugin is the rejection of the promise, not one of the call:
/// this call makes no error of its own.
pub fn to_slot<F, T>(future: F) -> Result<sys::Slot, JsError>
where
  F: Future<Output = T> + 'static,
  T: ToJs,
{
  to_slot_result(async move { Ok(future.await) })
}
