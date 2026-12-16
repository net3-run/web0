use core::{
  ffi::c_void,
  future::Future,
  mem::size_of,
  pin::Pin,
  ptr,
  task::{Context, Poll},
};
use std::sync::Arc;

use parking_lot::Mutex;
use web0_plugin_sys as sys;

use super::{caller_raw, empty_result, take_call};
use crate::{
  entry,
  env::{Env, call_env, host_table},
  error::{HostError, JsError},
};

/// The future of a closure of the plugin on the UI thread.
///
/// The first poll hands the closure to the host; the UI thread runs it where
/// there is no V8 and no host call, and the poll after the wake reads its
/// result. A closure that panics answers an error, and a dropped future leaves
/// the closure to the host, which frees it exactly once.
pub struct RunOnUi<F, R> {
  f: Option<F>,
  // The clone of the block the host owns: the future reads the result through
  // it, and a drop before the task runs only lets the clone go.
  block: Option<Arc<UiBlock<F, R>>>,
  token: sys::CallToken,
  ctx: u64,
  // The env of the first poll, as the one of a [`Call`].
  env: *mut sys::Env,
  done: bool,
}

// The future is never self-referential: a poll may move it out of its pin.
impl<F, R> Unpin for RunOnUi<F, R> {}

/// The closure and where its result goes, in one allocation: the UI thread
/// takes the closure and leaves the result under the same lock, which is never
/// held across the closure.
struct UiBlock<F, R> {
  inner: Mutex<UiInner<F, R>>,
}

struct UiInner<F, R> {
  f: Option<F>,
  out: Option<Result<R, JsError>>,
}

/// Runs the closure on the UI thread. A panic is caught here and answered as an
/// error of the future: it never unwinds across the boundary of the ABI.
unsafe extern "C" fn run_ui<F, R>(data: *mut c_void) -> sys::Status
where
  F: FnOnce() -> R,
  R: Send + 'static,
{
  if data.is_null() {
    return sys::ERR_ARG;
  }
  // SAFETY: the host runs the task of `Env::run_on_ui` once, and the block is
  // the one its `drop` frees.
  let block = unsafe { &*data.cast::<UiBlock<F, R>>() };
  let Some(f) = block.inner.lock().f.take() else {
    return sys::ERR_STATE;
  };
  let outcome = entry::guarded_text(f);
  let mut inner = block.inner.lock();
  match outcome {
    Ok(value) => {
      inner.out = Some(Ok(value));
      sys::OK
    }
    Err(text) => {
      inner.out = Some(Err(JsError::error(text)));
      sys::ERR_STATE
    }
  }
}

/// Frees the block of a UI task, exactly once: the host calls it on the UI
/// thread after the run, or on the thread of the context where it never ran.
unsafe extern "C" fn drop_ui<F, R>(data: *mut c_void) {
  if data.is_null() {
    return;
  }
  // SAFETY: the host drops the task of `Env::run_on_ui` once, and the block
  // came from `Arc::into_raw`.
  let _ = entry::guarded(|| drop(unsafe { Arc::from_raw(data.cast::<UiBlock<F, R>>()) }));
}

impl<F, R> RunOnUi<F, R> {
  fn new(f: F) -> Self {
    Self {
      f: Some(f),
      block: None,
      token: 0,
      ctx: 0,
      env: ptr::null_mut(),
      done: false,
    }
  }
}

impl<F, R> Future for RunOnUi<F, R>
where
  F: FnOnce() -> R + Send + 'static,
  R: Send + 'static,
{
  type Output = Result<R, JsError>;

  fn poll(self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<Self::Output> {
    let this = self.get_mut();
    if this.done {
      return Poll::Ready(Err(JsError::error("the task went over already")));
    }
    if let Some(f) = this.f.take() {
      let Some(env) = call_env() else {
        this.done = true;
        return Poll::Ready(Err(JsError::from(HostError::state())));
      };
      this.env = env;
      let Some(post) = host_table().map(|host| host.ui_post) else {
        this.done = true;
        return Poll::Ready(Err(JsError::from(HostError::abi())));
      };
      let caller_own = match caller_raw(env) {
        Ok(caller) => caller,
        Err(error) => {
          this.done = true;
          return Poll::Ready(Err(JsError::from(error)));
        }
      };
      // The origin of the caller stays alive until the task is taken.
      let caller = caller_own.to_sys();
      this.ctx = wake::register(cx.waker());
      let block = Arc::new(UiBlock {
        inner: Mutex::new(UiInner {
          f: Some(f),
          out: None,
        }),
      });
      let data = Arc::into_raw(Arc::clone(&block));
      let task = sys::UiTask {
        abi_version: sys::ABI_VERSION,
        struct_size: size_of::<sys::UiTask>() as u32,
        data: data.cast_mut().cast::<c_void>(),
        run: Some(run_ui::<F, R>),
        drop: Some(drop_ui::<F, R>),
      };
      let call = sys::Call {
        abi_version: sys::ABI_VERSION,
        struct_size: size_of::<sys::Call>() as u32,
        waker: wake::abi(this.ctx),
      };
      let mut token: sys::CallToken = 0;
      // SAFETY: the env is the one of the poll, the caller and the task live
      // for the call, and the token is local.
      let status = unsafe { post(env, &caller, &task, &call, &mut token) };
      if let Err(error) = HostError::of_status(status) {
        // The host did not take the task: the strong reference is the one of
        // the plugin still, and the closure goes with it.
        this.done = true;
        wake::remove(this.ctx);
        // SAFETY: the pointer came from `Arc::into_raw` just above.
        drop(unsafe { Arc::from_raw(data) });
        return Poll::Ready(Err(JsError::from(error)));
      }
      this.token = token;
      this.block = Some(block);
      return Poll::Pending;
    }
    let Some(block) = &this.block else {
      this.done = true;
      return Poll::Ready(Err(JsError::error("the task went over already")));
    };
    let (env, take) = match take_call() {
      Some(pair) => pair,
      None => {
        this.done = true;
        wake::remove(this.ctx);
        return Poll::Ready(Err(JsError::from(HostError::state())));
      }
    };
    let mut result = empty_result();
    // SAFETY: the env is the one of the poll, and the result is local.
    let status = unsafe { take(env, this.token, &mut result) };
    match status {
      sys::PENDING => {
        wake::set(this.ctx, cx.waker());
        Poll::Pending
      }
      sys::OK => {
        this.token = 0;
        this.done = true;
        wake::remove(this.ctx);
        match block.inner.lock().out.take() {
          Some(Ok(value)) => Poll::Ready(Ok(value)),
          Some(Err(error)) => Poll::Ready(Err(error)),
          None => Poll::Ready(Err(JsError::from(HostError::failed(result.status)))),
        }
      }
      other => {
        this.done = true;
        wake::remove(this.ctx);
        // A status other than OK names an error: OK is the branch above.
        Poll::Ready(Err(JsError::from(HostError::failed(other))))
      }
    }
  }
}

impl<F, R> Drop for RunOnUi<F, R> {
  fn drop(&mut self) {
    wake::remove(self.ctx);
    if self.token == 0 {
      return;
    }
    let env = if self.env.is_null() {
      match call_env() {
        Some(env) => env,
        None => return,
      }
    } else {
      self.env
    };
    // The cancel lives while a host is in: the drop reads the static and
    // skips where no host is, for a task that outlived the table of a test.
    let Some(host) = host_table() else {
      return;
    };
    // SAFETY: the env is the one of the call under way, and the token is the
    // one of this future.
    unsafe { (host.call_cancel)(env, self.token) };
  }
}

impl<'scope> Env<'scope> {
  /// Runs `f` on the UI thread, where there is no V8 and no host call, and
  /// answers its result here once it ran. The closure and the result are
  /// `Send`: no value of the isolate goes with them.
  pub fn run_on_ui<F, R>(f: F) -> RunOnUi<F, R>
  where
    F: FnOnce() -> R + Send + 'static,
    R: Send + 'static,
  {
    RunOnUi::new(f)
  }
}

pub(super) mod wake {
  use core::{
    sync::atomic::{AtomicUsize, Ordering},
    task::Waker,
  };

  use parking_lot::{Mutex, MutexGuard};
  use web0_plugin_sys as sys;

  use crate::entry;

  /// The shards of the table (2401): the count is a power of two, and the low
  /// bits of a slot index name the shard of the slot, so the calls in flight
  /// of the process share no lock but the one of their shard.
  const SHARD_N: usize = 64;

  /// The low bits of a slot index that name its shard.
  const SHARD_MASK: u32 = SHARD_N as u32 - 1;

  /// The bits of a slot index above the shard, which name its row of the slab.
  const SHARD_SHIFT: u32 = SHARD_N.trailing_zeros();

  /// One slot of the table: the generation of its id, and the waker of the
  /// future the id names.
  struct Slot {
    generation: u32,
    waker: Option<Waker>,
  }

  /// The slots whose index names the shard, one row of the slab each, and the
  /// indexes that are free: a call takes a slot and gives it back, so the slab
  /// stays as long as the most calls in flight of the shard.
  struct Shard {
    slot_li: Vec<Slot>,
    free_li: Vec<u32>,
  }

  impl Shard {
    const fn new() -> Self {
      Self {
        slot_li: Vec::new(),
        free_li: Vec::new(),
      }
    }
  }

  /// The shard `at`, locked.
  fn shard(at: usize) -> MutexGuard<'static, Shard> {
    static SHARD_LI: [Mutex<Shard>; SHARD_N] = [const { Mutex::new(Shard::new()) }; SHARD_N];
    SHARD_LI[at].lock()
  }

  /// The shard of the next registration: a round robin over the shards, so
  /// the registrations of the process spread over them.
  fn next_shard() -> usize {
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    NEXT.fetch_add(1, Ordering::Relaxed) & (SHARD_N - 1)
  }

  /// The id of the slot `index`, at `generation`: the low half names the
  /// slot, and the high half tells a reused slot from the one before it.
  const fn id_of(index: u32, generation: u32) -> u64 {
    ((generation as u64) << 32) | (index as u64 + 1)
  }

  /// The slot and the generation an id names, where the id names one.
  const fn slot_of(id: u64) -> Option<(u32, u32)> {
    let low = (id & 0xffff_ffff) as u32;
    if low == 0 {
      return None;
    }
    Some((low - 1, (id >> 32) as u32))
  }

  /// The row of the slab a slot index names, inside its shard.
  const fn row_of(index: u32) -> usize {
    (index >> SHARD_SHIFT) as usize
  }

  /// The id of a new waker, never 0 and never given twice. The table owns a
  /// clone of the waker from here on: one clone per call, on its first poll.
  pub fn register(waker: &Waker) -> u64 {
    let at = next_shard();
    let mut shard = shard(at);
    let index = match shard.free_li.pop() {
      Some(index) => index,
      // The row of a shard of more than 2^26 live calls: no process reaches
      // it, and the cast keeps the table of one word per slot.
      None => {
        let index = ((shard.slot_li.len() as u32) << SHARD_SHIFT) | at as u32;
        shard.slot_li.push(Slot {
          generation: 0,
          waker: None,
        });
        index
      }
    };
    let slot = &mut shard.slot_li[row_of(index)];
    slot.generation = slot.generation.wrapping_add(1);
    slot.waker = Some(waker.clone());
    id_of(index, slot.generation)
  }

  /// The waker of the poll under way names the future from now on. The polls
  /// of one task hand the same waker over: where the table has it already,
  /// the table keeps it without a clone.
  pub fn set(id: u64, waker: &Waker) {
    let Some((index, generation)) = slot_of(id) else {
      return;
    };
    let mut shard = shard((index & SHARD_MASK) as usize);
    let Some(slot) = shard.slot_li.get_mut(row_of(index)) else {
      return;
    };
    if slot.generation != generation {
      return;
    }
    if slot
      .waker
      .as_ref()
      .is_some_and(|held| held.will_wake(waker))
    {
      return;
    }
    slot.waker = Some(waker.clone());
  }

  /// Forgets the waker of `id` and gives its slot back, once: the generation
  /// moves on here, so a set or a wake of the id that went names nothing.
  pub fn remove(id: u64) {
    let Some((index, generation)) = slot_of(id) else {
      return;
    };
    let mut shard = shard((index & SHARD_MASK) as usize);
    let Some(slot) = shard.slot_li.get_mut(row_of(index)) else {
      return;
    };
    if slot.generation != generation {
      return;
    }
    slot.waker = None;
    slot.generation = slot.generation.wrapping_add(1);
    shard.free_li.push(index);
  }

  /// The wake of a call, from any thread: the future of `ctx` is polled again,
  /// and a ctx that went wakes nothing. The waker is taken out under the lock
  /// of its shard and woken outside of it, where it is the one owner left: no
  /// clone is made, and the wake of no other call waits for it. The waker of
  /// the plugin may panic, so it runs under the guard of an entry.
  unsafe extern "C" fn wake_of(ctx: u64) {
    let waker = {
      let Some((index, generation)) = slot_of(ctx) else {
        return;
      };
      let mut shard = shard((index & SHARD_MASK) as usize);
      let Some(slot) = shard.slot_li.get_mut(row_of(index)) else {
        return;
      };
      if slot.generation != generation {
        return;
      }
      slot.waker.take()
    };
    if let Some(waker) = waker {
      let _ = entry::guarded(|| waker.wake());
    }
  }

  pub fn abi(id: u64) -> sys::Waker {
    sys::Waker {
      ctx: id,
      wake: Some(wake_of),
    }
  }
}
