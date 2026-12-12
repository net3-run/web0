//! The functions of the page a plugin calls, and the channels that carry the
//! work of another thread to the thread of a function (0308).
//!
//! A function crosses a call as [`JsFunction`], a value of the call: `Env::call`
//! calls it there, `Env::keep` holds it across calls, and `Env::channel` takes
//! it across threads. A [`JsChannel`] names the function in the process and
//! posts the calls of any thread to the sequence of its context; the arguments
//! of a channel call are `ToJs + Send + 'static`, and they cross to slots on the
//! thread of the function, so no slot ever leaves it.
//!
//! The crate links nothing beyond `web0_plugin_sys`: the state of a call is a
//! `std::sync::Mutex`, as the pool of `task.rs` has it, and the poisoning of a
//! run is read past.

use core::{
  ffi::c_void,
  future::Future,
  marker::PhantomData,
  mem::size_of,
  pin::Pin,
  ptr, slice,
  task::{Context as TaskContext, Poll, Waker},
};
use std::sync::{Arc, Mutex, MutexGuard};

use web0_plugin_sys as sys;

use crate::{
  arena,
  convert::{FromJs, JsType, ToJs, tag_name},
  entry,
  env::{Env, Value, enter_call, host_table, none_slot, value_slot},
  error::JsError,
};

/// The greatest number of arguments one call of a function of the page takes.
pub const MAX_CALL_ARG: usize = 4;

/// A function of the page, as it reaches the plugin in one call.
///
/// It is no `Send`: a function lives in the context of its thread. A function
/// the plugin keeps across calls is a handle, and one it takes to another
/// thread is a [`JsChannel`].
#[derive(Clone, Copy)]
pub struct JsFunction<'scope> {
  word: sys::Value,
  _scope: PhantomData<&'scope ()>,
  _thread: PhantomData<*mut ()>,
}

impl<'scope> JsFunction<'scope> {
  pub(crate) const fn from_word(word: sys::Value) -> Self {
    Self {
      word,
      _scope: PhantomData,
      _thread: PhantomData,
    }
  }

  pub(crate) const fn word(self) -> sys::Value {
    self.word
  }
}

impl JsType for JsFunction<'_> {
  const TAG: sys::Tag = sys::TAG_FN;
  const NAME: &'static str = "function";
}

impl<'scope> FromJs<'scope> for JsFunction<'scope> {
  unsafe fn from_slot(_env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    if slot.tag != Self::TAG {
      return Err(JsError::type_error(format!(
        "wants function, got {}",
        tag_name(slot.tag)
      )));
    }
    // SAFETY: the tag says the union holds the word of a function of the call.
    Ok(Self::from_word(unsafe { slot.u.val }))
  }
}

impl ToJs for JsFunction<'_> {
  unsafe fn to_slot(&self, _env: &Env<'_>) -> Result<sys::Slot, JsError> {
    Ok(function_slot(self.word))
  }
}

/// The arguments of one call of a function of the page: a tuple of 0 to 4
/// values, each one `ToJs`.
pub trait CallArgs {
  /// Writes the slots of the arguments and answers how many there are.
  ///
  /// # Safety
  ///
  /// `env` is the env of the call that reads the slots.
  #[doc(hidden)]
  unsafe fn to_slot_li(
    &self,
    env: &Env<'_>,
    out: &mut [sys::Slot; MAX_CALL_ARG],
  ) -> Result<usize, JsError>;
}

impl CallArgs for () {
  unsafe fn to_slot_li(
    &self,
    _env: &Env<'_>,
    _out: &mut [sys::Slot; MAX_CALL_ARG],
  ) -> Result<usize, JsError> {
    Ok(0)
  }
}

macro_rules! call_args {
  ($len:literal, $(($at:tt, $ty:ident)),+) => {
    impl<$($ty: ToJs),+> CallArgs for ($($ty,)+) {
      unsafe fn to_slot_li(
        &self,
        env: &Env<'_>,
        out: &mut [sys::Slot; MAX_CALL_ARG],
      ) -> Result<usize, JsError> {
        $(
          // SAFETY: the env is the one of the call that reads the slots.
          out[$at] = unsafe { self.$at.to_slot(env)? };
        )+
        Ok($len)
      }
    }
  };
}

call_args!(1, (0, A));
call_args!(2, (0, A), (1, B));
call_args!(3, (0, A), (1, B), (2, C));
call_args!(4, (0, A), (1, B), (2, C), (3, D));

/// A function of the page kept across threads: the id of a channel of the
/// process, and the last clone lets the function go.
///
/// It is `Send + Sync`: the calls it posts travel from any thread to the
/// sequence of the context of the function. The arguments of a call are
/// `ToJs + Send + 'static`, and the host marshals them on the thread of the
/// function alone, so no slot of a call crosses a thread.
#[derive(Clone)]
pub struct JsChannel {
  inner: Arc<ChannelId>,
}

/// The id of a channel, and the drop of the last reference to it.
struct ChannelId(u64);

impl Drop for ChannelId {
  fn drop(&mut self) {
    let Some(channel_drop) = host_table().and_then(|host| host.channel_drop) else {
      return;
    };
    // SAFETY: the id names a channel of the process, and the host takes the
    // drop from any thread. A channel of a context that closed is gone already,
    // and an unknown id is a no-op.
    unsafe { channel_drop(self.0) };
  }
}

impl JsChannel {
  fn new(id: u64) -> Self {
    Self {
      inner: Arc::new(ChannelId(id)),
    }
  }

  /// The id of the channel in the process.
  #[must_use]
  pub fn id(&self) -> u64 {
    self.inner.0
  }

  /// Posts one call of the function and answers its result as a future of the
  /// JS thread. The arguments are marshalled on the thread of the function, and
  /// the first poll posts the call; a wake of the host polls it again once the
  /// call ran.
  ///
  /// The channel is `'static`, and so is the future: a plugin keeps it in a
  /// static of its own, where an async function takes it, since an env and a
  /// function of one call do not cross an `.await`.
  ///
  /// ```no_run
  /// use std::sync::OnceLock;
  ///
  /// use web0_plugin::{Env, JsChannel, JsError, JsFunction, export};
  ///
  /// static CHANNEL: OnceLock<JsChannel> = OnceLock::new();
  ///
  /// /// Keeps the function of the page the plugin calls back.
  /// #[export]
  /// pub fn listen(env: &Env<'_>, done: JsFunction<'_>) -> Result<u32, JsError> {
  ///   CHANNEL
  ///     .set(env.channel(&done)?)
  ///     .map_err(|_| JsError::error("the plugin listens once"))?;
  ///   Ok(0)
  /// }
  ///
  /// /// Calls the function back from the thread of its context.
  /// #[export]
  /// pub async fn ping(n: u32) -> Result<u32, JsError> {
  ///   let channel = CHANNEL
  ///     .get()
  ///     .ok_or_else(|| JsError::error("nothing listens"))?;
  ///   let answer: u32 = channel.call_async((n,)).await?;
  ///   Ok(answer + 1)
  /// }
  /// ```
  pub fn call_async<A, R>(&self, args: A) -> impl Future<Output = Result<R, JsError>> + 'static
  where
    A: CallArgs + Send + 'static,
    R: for<'scope> FromJs<'scope> + Send + 'static,
  {
    ChannelCall::<A, R> {
      channel: self.clone(),
      args: Some(args),
      shared: None,
      done: false,
    }
  }

  /// Posts one call of the function and waits for nothing: the call runs on the
  /// thread of the function, and its value goes nowhere. A channel that closed,
  /// and a context without a sequence, is an error.
  pub fn emit<A>(&self, args: A) -> Result<(), JsError>
  where
    A: CallArgs + Send + 'static,
  {
    let host = callback_host()?;
    let Some(channel_emit) = host.channel_emit else {
      return Err(abi_error());
    };
    // The block is the one of the plugin until the host takes it.
    let data = Box::into_raw(Box::new(EmitCall { args: Some(args) }));
    let desc = sys::ChannelDesc {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::ChannelDesc>() as u32,
      data: data.cast::<c_void>(),
      run: Some(emit_run::<A>),
      drop: Some(emit_drop::<A>),
    };
    // SAFETY: the descriptor lives for the call, and the host takes the block
    // on OK.
    match unsafe { channel_emit(self.id(), &desc) } {
      sys::OK => Ok(()),
      status => {
        // SAFETY: the host took nothing, and the block came from `into_raw`.
        unsafe { drop(Box::from_raw(data)) };
        Err(channel_status_error(status))
      }
    }
  }
}

/// The slot of a function of the page, as the ABI carries it.
const fn function_slot(word: sys::Value) -> sys::Slot {
  sys::Slot {
    tag: sys::TAG_FN,
    u: sys::SlotU { val: word },
  }
}

/// The error of a host that does not carry the callbacks of this ABI.
fn abi_error() -> JsError {
  JsError::error("the plugin and this client do not share an ABI")
}

/// The table of the host, where it carries the callbacks and the channels of
/// this ABI. A table that ends before them is one the calls of the group answer
/// the error of the ABI to, and the fields past its end are never read.
fn callback_host() -> Result<&'static sys::Host, JsError> {
  let host = host_table().ok_or_else(abi_error)?;
  match sys::callback_check(host) {
    sys::OK => Ok(host),
    _ => Err(abi_error()),
  }
}

/// The error of a host that refused a call of a channel.
fn channel_status_error(status: sys::Status) -> JsError {
  match status {
    sys::THROW => JsError::pending(),
    sys::ERR_ABI => abi_error(),
    sys::ERR_CLOSED => JsError::error("the channel is closed"),
    sys::ERR_STATE => JsError::error("the context has no task runner"),
    _ => JsError::error("the host cannot run the call"),
  }
}

/// The result of one call of a function of the page: the status, the slot the
/// host filled and the text of an exception.
struct CallOutcome {
  status: sys::Status,
  ret: sys::Slot,
  message: sys::Str,
}

/// Calls the function `fn_word` with `args` on the thread of `env`: the slots
/// are marshalled there, and `recv` is `undefined` where it is `None`.
fn invoke<'scope, A: CallArgs>(
  env: &Env<'scope>,
  fn_word: sys::Value,
  recv: Option<Value<'scope>>,
  args: &A,
  ret_tag: sys::Tag,
) -> Result<CallOutcome, JsError> {
  // A table short of the group answers the error of the ABI: no field past its
  // end is read.
  if sys::callback_check(env.host()) != sys::OK {
    return Err(abi_error());
  }
  let Some(value_call) = env.host().value_call else {
    return Err(abi_error());
  };
  let mut slot_li = [none_slot(); MAX_CALL_ARG];
  // SAFETY: the slots belong to the call of `env`.
  let argc = unsafe { args.to_slot_li(env, &mut slot_li)? };
  let fn_slot = function_slot(fn_word);
  let recv_slot = recv.map(|value| value_slot(value.word()));
  let mut ret = none_slot();
  let mut message = sys::Str {
    data: ptr::null(),
    len: 0,
  };
  // SAFETY: the function and the arguments are of this call, and the outputs
  // are local. The host reads the slots before it returns.
  let status = unsafe {
    value_call(
      env.raw(),
      &fn_slot,
      recv_slot
        .as_ref()
        .map_or(ptr::null(), |slot| slot as *const sys::Slot),
      slot_li.as_ptr(),
      argc as u32,
      ret_tag,
      &mut ret,
      &mut message,
    )
  };
  Ok(CallOutcome {
    status,
    ret,
    message,
  })
}

/// The value of one call of a function of the page, as `R`, or the exception of
/// the call.
fn convert<'scope, R: FromJs<'scope>>(
  env: &Env<'scope>,
  outcome: CallOutcome,
) -> Result<R, JsError> {
  match outcome.status {
    sys::OK => {
      if outcome.ret.tag == sys::TAG_NONE && !R::ALLOWS_MISSING {
        return Err(JsError::type_error("the function answered nothing"));
      }
      // SAFETY: the host filled the slot for this call.
      unsafe { R::from_slot(env, &outcome.ret) }
    }
    sys::THROW => {
      let message = outcome.message;
      if message.data.is_null() || message.len == 0 {
        return Err(JsError::pending());
      }
      // SAFETY: the host keeps the bytes for the call, which is the one under
      // way.
      let bytes = unsafe { slice::from_raw_parts(message.data.cast::<u8>(), message.len) };
      Err(JsError::pending_text(
        String::from_utf8_lossy(bytes).into_owned(),
      ))
    }
    sys::ERR_ABI => Err(abi_error()),
    sys::ERR_STATE | sys::ERR_CLOSED => Err(JsError::error("the context is gone")),
    _ => Err(JsError::error("the host cannot call the function")),
  }
}

/// Calls `f` with `this` as its receiver and `args`, and reads the value as
/// `R`.
pub(crate) fn call<'scope, R, A>(
  env: &Env<'scope>,
  f: &JsFunction<'_>,
  this: Option<Value<'scope>>,
  args: A,
) -> Result<R, JsError>
where
  R: FromJs<'scope>,
  A: CallArgs,
{
  let outcome = invoke(env, f.word(), this, &args, R::TAG)?;
  convert(env, outcome)
}

/// Keeps `f` across threads, as the channel of the context.
pub(crate) fn channel<'scope>(
  env: &Env<'scope>,
  f: &JsFunction<'scope>,
) -> Result<JsChannel, JsError> {
  if sys::callback_check(env.host()) != sys::OK {
    return Err(abi_error());
  }
  let Some(channel_new) = env.host().channel_new else {
    return Err(abi_error());
  };
  let slot = function_slot(f.word());
  let mut id = 0u64;
  // SAFETY: the slot is of this call, and the id is local.
  match unsafe { channel_new(env.raw(), &slot, &mut id) } {
    sys::OK if id != 0 => Ok(JsChannel::new(id)),
    sys::OK => Err(JsError::error("the host kept no function")),
    status => Err(channel_status_error(status)),
  }
}

/// The state of one channel call the future waits for: the result the run
/// leaves, and the waker of the poll that waits for it.
struct ChannelState<R> {
  inner: Mutex<ChannelInner<R>>,
}

struct ChannelInner<R> {
  result: Option<Result<R, JsError>>,
  waker: Option<Waker>,
  cancelled: bool,
}

impl<R> ChannelState<R> {
  fn new() -> Self {
    Self {
      inner: Mutex::new(ChannelInner {
        result: None,
        waker: None,
        cancelled: false,
      }),
    }
  }

  /// The state of the call. A panic of a run poisons the lock, and the result it
  /// wrote is still the one the future reads.
  fn lock(&self) -> MutexGuard<'_, ChannelInner<R>> {
    self
      .inner
      .lock()
      .unwrap_or_else(|poison| poison.into_inner())
  }
}

/// What the run of a channel call carries: the arguments, and where the result
/// goes. The host frees the block after the run, or in place of it.
struct CallBlock<A, R> {
  args: Option<A>,
  shared: Arc<ChannelState<R>>,
}

/// The run of one channel call, on the thread of the function: the arguments
/// are marshalled here, the call runs here, and the result wakes the future.
unsafe extern "C" fn call_run<A, R>(
  raw_env: *mut sys::Env,
  fn_word: sys::Value,
  data: *mut c_void,
) -> sys::Status
where
  A: CallArgs + Send + 'static,
  R: for<'scope> FromJs<'scope> + Send + 'static,
{
  let Some(host) = host_table() else {
    return sys::ERR_ARG;
  };
  if data.is_null() {
    return sys::ERR_ARG;
  }
  // SAFETY: the host passes the env of the call, and the block `call_async`
  // handed over, which it frees after this run.
  let env = unsafe { Env::from_raw(raw_env, host) };
  // The call under way on this thread: a handle the run drops goes with it, and
  // the bytes of a value it answers live until the host reads the slot. The
  // frames go before the wake, which polls the future of the plugin outside
  // this call.
  let waker = {
    let _call = enter_call(raw_env);
    let _arena = arena::enter();
    let block = unsafe { &mut *data.cast::<CallBlock<A, R>>() };
    let result = match block.args.take() {
      Some(args) => {
        invoke(&env, fn_word, None, &args, R::TAG).and_then(|outcome| convert(&env, outcome))
      }
      None => Err(JsError::error("the call went over already")),
    };
    let mut inner = block.shared.lock();
    inner.result = Some(result);
    if inner.cancelled {
      None
    } else {
      inner.waker.take()
    }
  };
  if let Some(waker) = waker {
    waker.wake();
  }
  sys::OK
}

/// Frees the block of a channel call, once, on the thread of the function.
unsafe extern "C" fn call_drop<A, R>(data: *mut c_void) {
  if data.is_null() {
    return;
  }
  // SAFETY: the block came from `into_raw` in the poll, and the host frees it
  // once. The drop of the arguments stays inside the guard: a panic must not
  // unwind across the ABI.
  let _ = entry::guarded(|| {
    drop(unsafe { Box::from_raw(data.cast::<CallBlock<A, R>>()) });
  });
}

/// The future of one channel call: the first poll posts it, and the polls after
/// it read the result.
struct ChannelCall<A, R> {
  channel: JsChannel,
  args: Option<A>,
  shared: Option<Arc<ChannelState<R>>>,
  // The result was answered: a poll after one is a bug of the executor, not a
  // reason to wait forever.
  done: bool,
}

impl<A, R> Future for ChannelCall<A, R>
where
  A: CallArgs + Send + 'static,
  R: for<'scope> FromJs<'scope> + Send + 'static,
{
  type Output = Result<R, JsError>;

  fn poll(self: Pin<&mut Self>, context: &mut TaskContext<'_>) -> Poll<Self::Output> {
    // SAFETY: the struct holds no reference to itself, and the arguments only
    // leave it on the first poll.
    let this = unsafe { self.get_unchecked_mut() };
    if this.done {
      return Poll::Ready(Err(JsError::error("the call went over already")));
    }
    if let Some(args) = this.args.take() {
      let shared = Arc::new(ChannelState::new());
      this.shared = Some(shared.clone());
      // The block is the one of the plugin until the host takes it.
      let data = Box::into_raw(Box::new(CallBlock {
        args: Some(args),
        shared,
      }));
      let desc = sys::ChannelDesc {
        abi_version: sys::ABI_VERSION,
        struct_size: size_of::<sys::ChannelDesc>() as u32,
        data: data.cast::<c_void>(),
        run: Some(call_run::<A, R>),
        drop: Some(call_drop::<A, R>),
      };
      let Some(channel_call) = callback_host().ok().and_then(|host| host.channel_call) else {
        // SAFETY: the host took nothing, and the block came from `into_raw`.
        unsafe { drop(Box::from_raw(data)) };
        this.done = true;
        return Poll::Ready(Err(abi_error()));
      };
      // The std waker of the poll is the one of the future of the plugin: the
      // run wakes it, and no channel waker of the ABI is needed.
      const NO_WAKER: sys::Waker = sys::Waker { ctx: 0, wake: None };
      // SAFETY: the descriptor lives for the call, and the host takes the block
      // on OK.
      let status = unsafe { channel_call(this.channel.id(), &desc, NO_WAKER) };
      if status != sys::OK {
        // SAFETY: the host took nothing, and the block came from `into_raw`.
        unsafe { drop(Box::from_raw(data)) };
        this.done = true;
        return Poll::Ready(Err(channel_status_error(status)));
      }
    }
    let Some(shared) = &this.shared else {
      this.done = true;
      return Poll::Ready(Err(JsError::error("the call went over already")));
    };
    let mut inner = shared.lock();
    match inner.result.take() {
      Some(result) => {
        inner.waker = None;
        this.done = true;
        Poll::Ready(result)
      }
      None => {
        // The one waker of this poll: the run wakes the host from the thread of
        // the function, and the host polls this future again.
        inner.waker = Some(context.waker().clone());
        Poll::Pending
      }
    }
  }
}

impl<A, R> Drop for ChannelCall<A, R> {
  fn drop(&mut self) {
    // The future went, so the run it waits for wakes nobody: the run reads the
    // flag and leaves its waker behind.
    if let Some(shared) = &self.shared {
      let mut inner = shared.lock();
      inner.cancelled = true;
      inner.waker = None;
    }
  }
}

/// What the run of one `emit` carries: the arguments alone, and no result.
struct EmitCall<A> {
  args: Option<A>,
}

/// The run of one `emit`, on the thread of the function: the call runs, and
/// its value goes nowhere.
unsafe extern "C" fn emit_run<A>(
  raw_env: *mut sys::Env,
  fn_word: sys::Value,
  data: *mut c_void,
) -> sys::Status
where
  A: CallArgs + Send + 'static,
{
  let Some(host) = host_table() else {
    return sys::ERR_ARG;
  };
  if data.is_null() {
    return sys::ERR_ARG;
  }
  // SAFETY: the host passes the env of the call, and the block `emit` handed
  // over, which it frees after this run.
  let env = unsafe { Env::from_raw(raw_env, host) };
  // The call under way on this thread, as the run of an awaited channel call
  // has it: the bytes and the handles of the call go with it.
  let _call = enter_call(raw_env);
  let _arena = arena::enter();
  let block = unsafe { &mut *data.cast::<EmitCall<A>>() };
  let Some(args) = block.args.take() else {
    return sys::ERR_ARG;
  };
  match invoke(&env, fn_word, None, &args, sys::TAG_NONE) {
    Ok(outcome) if outcome.status == sys::OK => sys::OK,
    Ok(outcome) => outcome.status,
    Err(error) if error.is_pending() => sys::THROW,
    Err(_) => sys::ERR_ARG,
  }
}

/// Frees the block of one `emit`, once, on the thread of the function.
unsafe extern "C" fn emit_drop<A>(data: *mut c_void) {
  if data.is_null() {
    return;
  }
  // SAFETY: the block came from `into_raw` in `emit`, and the host frees it
  // once. The drop of the arguments stays inside the guard: a panic must not
  // unwind across the ABI.
  let _ = entry::guarded(|| drop(unsafe { Box::from_raw(data.cast::<EmitCall<A>>()) }));
}
