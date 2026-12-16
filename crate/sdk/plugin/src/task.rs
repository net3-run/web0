//! Work of the plugin on a thread of the pool of the host (0306).
//!
//! [`spawn_blocking`] runs a closure off the thread of the context and answers
//! its result as a future of the JS thread: the first poll hands the work to
//! the pool with the waker of the poll, and the worker wakes the context once
//! the result is there. The closure and the result are `Send` and `'static`: a
//! [`PinnedBuf`](crate::PinnedBuf), a `Js` value and an [`Env`](crate::Env) stay
//! on the thread of their context. A panic of the closure is an `Error` where
//! the plugin is built to unwind, and a future dropped before the work ends
//! wakes nothing.
//!
//! The state of a work is a `parking_lot::Mutex`: a panic of a worker leaves
//! the lock usable, and the crate links nothing beyond `web0_plugin_sys` and
//! `parking_lot`.

use core::{
  ffi::c_void,
  future::Future,
  mem::size_of,
  pin::Pin,
  task::{Context, Poll, Waker},
};
use std::sync::Arc;

use parking_lot::{Mutex, MutexGuard};
use web0_plugin_sys as sys;

use crate::{
  entry,
  env::{call_env, host_table},
  error::JsError,
};

/// The closure, the result it leaves, the waker of the poll that waits for it,
/// and whether the future went.
struct Inner<F, R> {
  f: Option<F>,
  result: Option<Result<R, JsError>>,
  waker: Option<Waker>,
  cancelled: bool,
}

/// The work and the state it fills, in one allocation: the worker takes the
/// closure and the future reads the result under the same lock, which is never
/// held across the closure, so a cancelled future does not wait for the work.
struct Call<F, R> {
  inner: Mutex<Inner<F, R>>,
}

impl<F, R> Call<F, R> {
  fn new(f: F) -> Self {
    Self {
      inner: Mutex::new(Inner {
        f: Some(f),
        result: None,
        waker: None,
        cancelled: false,
      }),
    }
  }

  /// The state of the work: the one lock of the block.
  fn lock(&self) -> MutexGuard<'_, Inner<F, R>> {
    self.inner.lock()
  }
}

/// Runs the work on the thread of the pool: no env, no V8 and no host call,
/// then one wake of the context.
unsafe extern "C" fn run<F, R>(data: *mut c_void)
where
  F: FnOnce() -> R + Send + 'static,
  R: Send + 'static,
{
  if data.is_null() {
    return;
  }
  // SAFETY: `data` is the block `spawn` made, which the host holds until it
  // runs this once.
  let call = unsafe { &*data.cast::<Call<F, R>>() };
  let Some(f) = call.lock().f.take() else {
    return;
  };
  let result = match entry::guarded(f) {
    Ok(value) => Ok(value),
    Err(_) => Err(JsError::error("the plugin panicked")),
  };
  let waker = {
    let mut inner = call.lock();
    inner.result = Some(result);
    // A future that went waits for nothing: the result stays for no one.
    if inner.cancelled {
      None
    } else {
      inner.waker.take()
    }
  };
  if let Some(waker) = waker {
    waker.wake();
  }
}

/// Frees the block of the work, once: the host calls it after `run`, or in
/// place of it where the pool never ran the work. The future's clone went
/// already, or goes with its own drop, so the count names the host only.
unsafe extern "C" fn drop_call<F, R>(data: *mut c_void) {
  if data.is_null() {
    return;
  }
  // SAFETY: `data` is the block `spawn` handed over, and the host drops it
  // once. A panic of a `Drop` of the closure is caught here: it must not
  // unwind across the boundary of the ABI.
  let _ = entry::guarded(|| drop(unsafe { Arc::from_raw(data.cast::<Call<F, R>>()) }));
}

/// The future of [`spawn_blocking`]: the first poll hands the work to the host,
/// and the polls after it read the result.
pub struct Blocking<F, R> {
  f: Option<F>,
  // The clone of the block the host owns: the future reads the result through
  // it, and a drop before the work ends only marks the block cancelled.
  call: Option<Arc<Call<F, R>>>,
  // The result was answered: a poll after one is a bug of the executor, not a
  // reason to wait forever.
  done: bool,
}

impl<F, R> Future for Blocking<F, R>
where
  F: FnOnce() -> R + Send + 'static,
  R: Send + 'static,
{
  type Output = Result<R, JsError>;

  fn poll(self: Pin<&mut Self>, context: &mut Context<'_>) -> Poll<Self::Output> {
    // SAFETY: the struct holds no reference to itself, and the closure only
    // leaves it on the first poll.
    let this = unsafe { self.get_unchecked_mut() };
    if this.done {
      return Poll::Ready(Err(JsError::error("the work went over already")));
    }
    if let Some(f) = this.f.take() {
      let call = Arc::new(Call::new(f));
      this.call = Some(Arc::clone(&call));
      if let Err(error) = spawn(call) {
        this.done = true;
        return Poll::Ready(Err(error));
      }
    }
    let Some(call) = &this.call else {
      this.done = true;
      return Poll::Ready(Err(JsError::error("the work went over already")));
    };
    let mut inner = call.lock();
    match inner.result.take() {
      Some(result) => {
        // The work answered: the waker of the poll is of no use any more.
        inner.waker = None;
        this.done = true;
        Poll::Ready(result)
      }
      None => {
        // The one waker of this poll: the worker wakes the context from the
        // thread of the pool, and the host polls this future again.
        inner.waker = Some(context.waker().clone());
        Poll::Pending
      }
    }
  }
}

impl<F, R> Drop for Blocking<F, R> {
  fn drop(&mut self) {
    // The future went, so the work it waits for wakes nobody: the worker reads
    // the flag and leaves its waker behind.
    if let Some(call) = &self.call {
      let mut inner = call.lock();
      inner.cancelled = true;
      inner.waker = None;
    }
  }
}

/// Runs `f` on a thread of the pool of the host and answers its result as a
/// future of the JS thread.
///
/// The closure and the result are `Send` and `'static`: a value of the isolate,
/// a [`PinnedBuf`](crate::PinnedBuf) or a `Js` handle is no work for another
/// thread. A panic of the closure is an `Error` of the promise.
///
/// # Examples
///
/// ```no_run
/// # use web0_plugin::{JsError, export};
/// #[export]
/// pub async fn digest(text: String) -> Result<u64, JsError> {
///   web0_plugin::spawn_blocking(move || text.len() as u64).await
/// }
/// # fn main() {}
/// ```
pub fn spawn_blocking<F, R>(f: F) -> impl Future<Output = Result<R, JsError>> + 'static
where
  F: FnOnce() -> R + Send + 'static,
  R: Send + 'static,
{
  Blocking {
    f: Some(f),
    call: None,
    done: false,
  }
}

/// Hands `f` and the state of its result to the host. The block is the one of
/// the host from the moment the call takes it, and the one of the plugin until
/// then, exactly one owner.
fn spawn<F, R>(call: Arc<Call<F, R>>) -> Result<(), JsError>
where
  F: FnOnce() -> R + Send + 'static,
  R: Send + 'static,
{
  let Some(env) = call_env() else {
    return Err(JsError::error("the context is gone"));
  };
  let Some(host) = host_table() else {
    return Err(JsError::error("the host is gone"));
  };
  let Some(spawn) = host.spawn_blocking else {
    return Err(JsError::error("the host cannot run work off the thread"));
  };
  // The host owns one strong reference on OK: the raw pointer leaves this
  // frame, and the future holds the other one to read the result.
  let data = Arc::into_raw(call);
  let desc = sys::BlockingDesc {
    abi_version: sys::ABI_VERSION,
    struct_size: size_of::<sys::BlockingDesc>() as u32,
    data: data.cast_mut().cast::<c_void>(),
    run: Some(run::<F, R>),
    drop: Some(drop_call::<F, R>),
  };
  // SAFETY: the env is the one of the poll, and the descriptor lives for the
  // call; the host takes the block on OK.
  let status = unsafe { spawn(env, &desc) };
  if status != sys::OK {
    // The host did not take the work: the strong reference is the one of the
    // plugin still, and the closure drops with it.
    drop(unsafe { Arc::from_raw(data) });
    return match status {
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the host cannot run work off the thread")),
    };
  }
  Ok(())
}
