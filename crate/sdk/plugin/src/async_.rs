//! The futures of a plugin (0306).
//!
//! An exported `async fn` answers JS with a Promise. The host polls the future
//! as soon as the entry returns, and again on the thread of the context each
//! time the waker of a pending poll fires. Work of a thread pool comes back
//! through the same waker, so a plugin brings no runtime of its own.
//!
//! The future is a block of the plugin: `data` is its address, and the host
//! drops it exactly once, on the thread of the context, with the `drop` of the
//! head. A poll never frees it, and the host converts the value it answered
//! with after the poll returns.
//!
//! The waker of the block counts the references to it: the host's, and one per
//! clone a task of another thread keeps. The last reference frees the block, so
//! a wake that races the drop of the future reads no freed byte.

use core::{
  ffi::c_void,
  future::Future,
  mem::{ManuallyDrop, offset_of, size_of},
  pin::Pin,
  ptr,
  sync::atomic::{AtomicUsize, Ordering},
  task::{Context as TaskContext, Poll, RawWaker, RawWakerVTable, Waker},
};

use web0_plugin_sys as sys;

use crate::{
  arena,
  convert::ToJs,
  entry,
  env::{Env, enter_call, host_table},
  error::JsError,
};

/// The waker the host hands a poll: an id of the process, the wake that may
/// fire on any thread, a task of a pool included, and the references to the
/// block of the future. It lives in the block, so a poll allocates no waker.
struct HostWaker {
  ctx: u64,
  wake: Option<unsafe extern "C" fn(u64)>,
  // The host's reference, and one per waker clone.
  refs: AtomicUsize,
  // Frees the block once the last reference goes.
  free: unsafe fn(*const HostWaker),
}

/// A clone takes a reference on the block, which keeps the waker valid past the
/// drop of the future; a wake calls the function of the host with the id, and a
/// drop gives the reference back.
static HOST_WAKER: RawWakerVTable =
  RawWakerVTable::new(waker_clone, waker_wake, waker_wake, waker_drop);

unsafe fn waker_clone(data: *const ()) -> RawWaker {
  // SAFETY: `data` names the waker of a live block, which a clone is allowed to
  // keep: the reference it takes is the one of the clone.
  let host = unsafe { &*data.cast::<HostWaker>() };
  host.refs.fetch_add(1, Ordering::Relaxed);
  RawWaker::new(data, &HOST_WAKER)
}

unsafe fn waker_wake(data: *const ()) {
  // SAFETY: `data` names the waker of a block the clone holds a reference on.
  let host = unsafe { &*data.cast::<HostWaker>() };
  if let Some(wake) = host.wake {
    // SAFETY: the host handed the wake with the id.
    unsafe { wake(host.ctx) };
  }
}

unsafe fn waker_drop(data: *const ()) {
  let host = unsafe { &*data.cast::<HostWaker>() };
  // SAFETY: the reference of this waker goes.
  unsafe { release(host) };
}

/// Gives a reference to the block of `waker` back, and frees the block where it
/// was the last one.
unsafe fn release(waker: &HostWaker) {
  if waker.refs.fetch_sub(1, Ordering::AcqRel) == 1 {
    // SAFETY: the future dropped before the host gave its reference back, and
    // no waker is left.
    unsafe { (waker.free)(ptr::from_ref(waker)) };
  }
}

/// Frees the block the `waker` belongs to: the waker names the block from its
/// own address, and the future of the block dropped already.
unsafe fn free_block<F>(waker: *const HostWaker) {
  let block = unsafe { waker.byte_sub(offset_of!(PluginFuture<F>, state.waker)) };
  // SAFETY: the bytes at `block` are the block `to_slot_result` made, and no
  // reference to it is left.
  drop(unsafe { Box::from_raw(block.cast_mut().cast::<PluginFuture<F>>()) });
}

/// The future of one call and the waker of its last poll: the host hands a
/// waker with each poll, and the clone a task of another thread took wakes the
/// context once.
struct FutureState<F> {
  // The future drops through [`FutureState::drop_future`], which marks it dead
  // before the drop: a panic of its `Drop` leaves nothing to drop twice.
  future: ManuallyDrop<F>,
  live: bool,
  // The waker of the first poll, inline in the block: the clones of it hold a
  // reference on the block, so no waker of it allocates.
  waker: HostWaker,
  // The block has the id and the wake of the host: a later poll keeps them.
  woken: bool,
}

impl<F> FutureState<F> {
  fn new(future: F) -> Self {
    Self {
      future: ManuallyDrop::new(future),
      live: true,
      waker: HostWaker {
        ctx: 0,
        wake: None,
        refs: AtomicUsize::new(1),
        free: free_block::<F>,
      },
      woken: false,
    }
  }

  /// The waker of this poll, made on the first one: a waker of the same id
  /// wakes the context whatever poll its clone belongs to. The reference of the
  /// waker that goes with it keeps the block alive past the drop of the future.
  fn waker(&mut self, raw: sys::Waker) -> Waker {
    if !self.woken {
      self.waker.ctx = raw.ctx;
      self.waker.wake = raw.wake;
      self.woken = true;
    }
    self.waker.refs.fetch_add(1, Ordering::Relaxed);
    // SAFETY: the host holds the block by pointer and never moves it, so the
    // waker stays where it is for the life of the block.
    unsafe {
      Waker::from_raw(RawWaker::new(
        ptr::from_ref(&self.waker).cast(),
        &HOST_WAKER,
      ))
    }
  }

  /// Drops the future in place, once, on the thread of the context.
  fn drop_future(&mut self) {
    if self.live {
      // The flag goes first: a panic of the drop leaves nothing to drop twice.
      self.live = false;
      // SAFETY: the payload drops once, where the block stands.
      unsafe { ptr::drop_in_place(&mut *self.future) };
    }
  }
}

impl<F> Drop for FutureState<F> {
  fn drop(&mut self) {
    self.drop_future();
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
  let state = &mut block.state;
  if !state.live {
    // The future answered already: a second poll is a bug of the host.
    return sys::ERR_ARG;
  }
  // SAFETY: the env is the one of this poll, and it lives for the call.
  let env = unsafe { Env::from_raw(raw_env, host) };
  // A handle the future holds lets its slot go with this poll, and the bytes of
  // a value it answers live until the host reads the slot.
  let _call = enter_call(raw_env);
  let _arena = arena::enter();
  let waker = state.waker(waker);
  let outcome = entry::guarded(|| {
    let future = &mut *state.future;
    let mut context = TaskContext::from_waker(&waker);
    // SAFETY: the host holds the block by pointer and never moves it, so the
    // future keeps its address for every poll, as `Pin` requires.
    match unsafe { Pin::new_unchecked(future) }.poll(&mut context) {
      Poll::Pending => Ok(None),
      Poll::Ready(Ok(value)) => {
        // SAFETY: the env is the one of the poll.
        let slot = unsafe { value.to_slot(&env) };
        // The future answered: it drops in place here, inside the guard, where
        // the env of the poll is, so a handle it held goes with it.
        state.drop_future();
        slot.map(Some)
      }
      Poll::Ready(Err(error)) => {
        state.drop_future();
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
    Ok(Ok(None)) => sys::PENDING,
    Ok(Err(error)) => {
      if !error.is_pending() {
        env.throw(&error);
      }
      sys::THROW
    }
    Err(_) => {
      // A future that panicked drops with the block, which the host frees
      // once: the drop it would run here is the one of `drop_block`.
      env.throw(&JsError::error("the plugin panicked"));
      sys::THROW
    }
  }
}

/// Frees the block of a future, once, on the thread of the context. It calls
/// nothing of V8 and nothing of the host: the handles and the pins a future
/// held go with the close of the context. A panic of a `Drop` of the future is
/// caught here, where it cannot unwind across the boundary of the ABI.
///
/// The host gives its reference back after the drop of the future: a waker a
/// task of another thread still holds keeps the block alive, and the last
/// reference frees it.
unsafe extern "C" fn drop_block<F>(data: *mut c_void) {
  if data.is_null() {
    return;
  }
  // SAFETY: `data` is the block `to_slot_result` made, and the host drops it
  // exactly once.
  let block = data.cast::<PluginFuture<F>>();
  let _ = entry::guarded(|| unsafe { (*block).state.drop_future() });
  // SAFETY: the reference of the host goes, after the future it names.
  unsafe { release(&(*block).state.waker) };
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
    state: FutureState::new(future),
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
