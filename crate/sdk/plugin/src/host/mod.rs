//! The windows and the UI thread of the host (1302).
//!
//! A plugin acts as what the host says it is: [`Env::caller`] answers the
//! identity the host filled from the context of the call, and every window
//! operation travels to the UI thread of the browser and back through the
//! waker of a [`Call`]. The two calls that answer at once are the identity and
//! the capabilities of the platform; everything else is a future.
//!
//! ```
//! # use web0_plugin::{Env, JsError, WindowOptions};
//! # async fn demo() -> Result<(), JsError> {
//! let window = Env::create_window(WindowOptions::new("index.html")).await?;
//! Env::window(window).show().await?;
//! let state = Env::window(window).bounds().await?;
//! let _ = (state.bounds.width, state.bounds.height);
//! Ok(())
//! # }
//! ```
//!
//! [`Call`] is a future of the JS thread: it is not `Send`, it calls the host
//! on its first poll, and it lets its slot go when it is dropped. A call that
//! completes after the future went wakes nothing. [`Env::run_on_ui`] runs a
//! closure of the plugin on the UI thread, where there is no V8 and no host
//! call, and answers its result on the JS thread.
//!
//! [`KeepAliveGuard`] counts one demand of the context it was made in, so a
//! plugin that holds a tray icon, or another reason to stay up, keeps the app
//! alive while no window is left.

use core::{
  fmt,
  future::Future,
  marker::PhantomData,
  mem::size_of,
  pin::Pin,
  ptr,
  slice::from_raw_parts,
  task::{Context, Poll},
};
use std::string::String;

use web0_plugin_sys as sys;

use self::{ui::wake, window::Op};
use crate::{
  convert::{FromJs, JsType, ToJs},
  env::{Env, call_env, host_table},
  error::{HostError, JsError},
};

/// One table of ABI values, in the order of the variants of `$ty`: `abi` reads
/// it by the discriminant, and `of` scans the same table back. The metas in
/// front of the type belong to `abi`; `of` stays hidden.
macro_rules! abi_li {
  ($(#[$abi_meta:meta])* $ty:ident, $abi:ty, [$($raw:path => $variant:ident),+ $(,)?]) => {
    impl $ty {
      /// The ABI value of each variant, in the order of the variants.
      const ABI_LI: [(Self, $abi); abi_li!(@count $($variant),+)] =
        [$((Self::$variant, $raw)),+];

      $(#[$abi_meta])*
      #[must_use]
      pub const fn abi(self) -> $abi {
        Self::ABI_LI[self as usize].1
      }

      #[doc(hidden)]
      #[must_use]
      pub const fn of(abi: $abi) -> Option<Self> {
        let mut at = 0;
        while at < Self::ABI_LI.len() {
          if Self::ABI_LI[at].1 == abi {
            return Some(Self::ABI_LI[at].0);
          }
          at += 1;
        }
        None
      }
    }

    // The table is in the order of the discriminants: `abi` reads it by index.
    const _: () = {
      let mut at = 0;
      while at < $ty::ABI_LI.len() {
        assert!($ty::ABI_LI[at].0 as usize == at);
        at += 1;
      }
    };
  };
  (@count $($variant:ident),+) => { <[()]>::len(&[$(abi_li!(@one $variant)),+]) };
  (@one $variant:ident) => { () };
}

mod event;
mod keep_alive;
mod ui;
mod window;

pub use event::{Subscription, WindowEvent, WindowEventKind};
pub use keep_alive::KeepAliveGuard;
pub use ui::RunOnUi;
pub use window::{
  Mode, Nav, Rect, Shape, ShowState, Trust, WindowCapabilities, WindowChange, WindowOptions,
  WindowState,
};

/// The kind of the caller of a plugin function.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CallerKind {
  /// The startup script, which speaks for the application.
  Host,
  /// A frame of a page.
  Page,
  /// A worker of the page.
  Worker,
}

impl CallerKind {
  /// The ABI value of each kind, in the order of the variants.
  const ABI_LI: [(Self, sys::CallerKind); 3] = [
    (Self::Host, sys::CALLER_HOST),
    (Self::Page, sys::CALLER_PAGE),
    (Self::Worker, sys::CALLER_WORKER),
  ];

  /// The ABI value of the kind.
  #[must_use]
  pub const fn abi(self) -> sys::CallerKind {
    Self::ABI_LI[self as usize].1
  }

  /// The kind an ABI value names. A value this ABI does not name is no caller.
  fn of(abi: sys::CallerKind) -> Result<Self, HostError> {
    match abi {
      sys::CALLER_HOST => Ok(Self::Host),
      sys::CALLER_PAGE => Ok(Self::Page),
      sys::CALLER_WORKER => Ok(Self::Worker),
      _ => Err(HostError::arg()),
    }
  }
}

/// Who calls, as the host filled it. The identity of a page or a worker comes
/// from the host, never from the arguments of the call; `window_id` is a hint
/// the UI thread checks again against the token of the frame.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Caller {
  /// What the caller is.
  pub kind: CallerKind,
  /// The window the host had in hand, `WindowId(0)` where it had none.
  pub window_id: WindowId,
  /// The id of the host context, of the process.
  pub context: u64,
  /// The high word of the token of the frame or worker.
  pub token_hi: u64,
  /// The low word of the token of the frame or worker.
  pub token_lo: u64,
  /// The origin of the context.
  pub origin: String,
}

impl Caller {
  fn of(raw: &sys::Caller) -> Result<Self, HostError> {
    let origin = if raw.origin.data.is_null() || raw.origin.len == 0 {
      String::new()
    } else {
      // SAFETY: the host lends the bytes for the call, and they are UTF-8.
      let bytes = unsafe { from_raw_parts(raw.origin.data.cast::<u8>(), raw.origin.len) };
      String::from_utf8_lossy(bytes).into_owned()
    };
    Ok(Self {
      kind: CallerKind::of(raw.kind)?,
      window_id: WindowId::from_raw(raw.window_id),
      context: raw.context,
      token_hi: raw.token_hi,
      token_lo: raw.token_lo,
      origin,
    })
  }

  fn to_sys(&self) -> sys::Caller {
    sys::Caller {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::Caller>() as u32,
      kind: self.kind.abi(),
      window_id: self.window_id.to_raw(),
      context: self.context,
      token_hi: self.token_hi,
      token_lo: self.token_lo,
      origin: sys::Str {
        data: self.origin.as_ptr().cast(),
        len: self.origin.len(),
      },
    }
  }
}

/// The answer of a window call, as `Call<T>` reads it from the slot.
#[doc(hidden)]
pub trait CallAnswer: Sized {
  /// The value of a result the host said is OK.
  fn answer(result: &sys::CallResult) -> Self;
}

impl CallAnswer for () {
  fn answer(_result: &sys::CallResult) {}
}

impl CallAnswer for WindowId {
  fn answer(result: &sys::CallResult) -> Self {
    WindowId::from_raw(result.window_id)
  }
}

impl CallAnswer for WindowState {
  fn answer(result: &sys::CallResult) -> Self {
    WindowState::of(&result.state)
  }
}

impl CallAnswer for String {
  fn answer(result: &sys::CallResult) -> Self {
    if result.message.data.is_null() || result.message.len == 0 {
      return String::new();
    }
    // SAFETY: the host lends the bytes for the `call_take` call, and they are
    // UTF-8.
    let bytes = unsafe { from_raw_parts(result.message.data.cast::<u8>(), result.message.len) };
    String::from_utf8_lossy(bytes).into_owned()
  }
}

/// The id of a window of the client. The field is private, so a plugin names a
/// window with a [`Window`] and never reads an integer of the ABI.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct WindowId(i64);

impl WindowId {
  /// The id of a window, from the integer of the ABI: a host, or a test of the
  /// SDK, reads one there.
  #[doc(hidden)]
  #[must_use]
  pub const fn from_raw(id: i64) -> Self {
    Self(id)
  }

  /// The integer of the ABI that names the window.
  pub(crate) const fn to_raw(self) -> i64 {
    self.0
  }
}

impl JsType for WindowId {
  const TAG: sys::Tag = sys::TAG_I64;
  const NAME: &'static str = "number";
}

impl<'scope> FromJs<'scope> for WindowId {
  unsafe fn from_slot(env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    // SAFETY: the caller passes a slot of the call.
    unsafe { i64::from_slot(env, slot) }.map(Self)
  }
}

impl ToJs for WindowId {
  unsafe fn to_slot(&self, env: &Env<'_>) -> Result<sys::Slot, JsError> {
    // SAFETY: the env is the one of the call the slot is read in.
    unsafe { self.0.to_slot(env) }
  }
}

/// A window of the client, as the plugin names it. The operations travel to
/// the UI thread, and the events come back on the thread of the context.
///
/// A window is no borrow of the call that made it: every operation reads the
/// env of the poll under way, so a window survives the `.await` of a function
/// that took no [`Env`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Window {
  id: WindowId,
}

impl Window {
  /// Shows the window.
  pub fn show(self) -> Call<()> {
    Call::new(Op::Show(self.id))
  }

  /// Hides the window.
  pub fn hide(self) -> Call<()> {
    Call::new(Op::Hide(self.id))
  }

  /// Closes the window. The subscriptions to it hear `closed` and go.
  pub fn close(self) -> Call<()> {
    Call::new(Op::Close(self.id))
  }

  /// The content area of the window.
  pub fn bounds(self) -> Call<WindowState> {
    Call::new(Op::BoundsGet(self.id))
  }

  /// Puts the content area of the window at `bounds`.
  pub fn set_bounds(self, bounds: Rect) -> Call<()> {
    Call::new(Op::BoundsSet(self.id, bounds))
  }

  /// Puts the top left of the content area at `x`, `y`.
  pub fn move_to(self, x: i32, y: i32) -> Call<()> {
    Call::new(Op::Move(self.id, x, y))
  }

  /// Starts one move of the window by the system.
  pub fn drag(self) -> Call<()> {
    Call::new(Op::Drag(self.id))
  }

  /// Sends the mouse to the window below, or stops sending it there.
  pub fn ignore_mouse(self, ignore: bool, forward: bool) -> Call<()> {
    Call::new(Op::IgnoreMouse(self.id, ignore, forward))
  }

  /// Changes the shape of the window, as far as the platform supports it.
  pub fn set_shape(self, shape: Shape) -> Call<()> {
    Call::new(Op::ShapeSet(self.id, shape))
  }

  /// The text of the title bar.
  pub fn title(self) -> Call<String> {
    Call::new(Op::TitleGet(self.id))
  }

  /// Writes the text of the title bar.
  pub fn set_title(self, title: impl Into<String>) -> Call<()> {
    Call::new(Op::TitleSet(self.id, title.into()))
  }

  /// Gives the window the focus.
  pub fn focus(self) -> Call<()> {
    Call::new(Op::Focus(self.id))
  }

  /// Puts the window in the task bar.
  pub fn minimize(self) -> Call<()> {
    Call::new(Op::Minimize(self.id))
  }

  /// Makes the window as large as the screen keeps it.
  pub fn maximize(self) -> Call<()> {
    Call::new(Op::Maximize(self.id))
  }

  /// Brings the window back from the task bar, or from its largest size.
  pub fn restore(self) -> Call<()> {
    Call::new(Op::Restore(self.id))
  }

  /// Changes the bounds, the title and the shape in one round trip: what
  /// `change` names, and nothing else.
  pub fn set(self, change: WindowChange) -> Call<()> {
    Call::new(Op::Set(self.id, change))
  }

  /// Subscribes the context to the events of the window. The subscription
  /// answers at once; the events come on the thread of the context, and a
  /// refusal leaves the callback to hear nothing.
  ///
  /// The env is a parameter, so the compiler refuses a subscription made
  /// outside a call of the plugin.
  pub fn on<F>(self, env: &Env<'_>, kind_mask: u32, cb: F) -> Result<Subscription, JsError>
  where
    F: FnMut(&WindowEvent) + 'static,
  {
    env.subscribe(self.id, kind_mask, cb)
  }

  /// Stops the events of a subscription, and answers the refusal of the host
  /// where it makes none.
  pub fn off(self, env: &Env<'_>, subscription: Subscription) -> Result<(), JsError> {
    env.unsubscribe(subscription)
  }
}

impl<'scope> Env<'scope> {
  /// The identity the host filled for this context: the main script speaks for
  /// the application, a frame for the window it is the page of, and a worker
  /// for the window of its origin.
  ///
  /// # Errors
  ///
  /// The host of this ABI has no identity, or answers one this SDK refuses.
  pub fn caller(&self) -> Result<Caller, JsError> {
    caller_raw(self.raw()).map_err(JsError::from)
  }

  /// What the platform of this build can do with a window. A cached snapshot:
  /// the UI thread checks again.
  ///
  /// # Errors
  ///
  /// The host of this ABI has no capability snapshot.
  pub fn capabilities(&self) -> Result<WindowCapabilities, JsError> {
    let cap = host_table()
      .ok_or_else(|| JsError::from(HostError::abi()))?
      .window_cap;
    let mut bits = 0;
    // SAFETY: the env is the one of the call, and the bits are local.
    let status = unsafe { cap(self.raw(), &mut bits) };
    HostError::of_status(status).map_err(JsError::from)?;
    Ok(WindowCapabilities::of(bits))
  }

  /// Makes a window. The UI thread checks the identity and the capability of
  /// the caller again: a window gets no more than the caller holds.
  ///
  /// The call reads the env of the poll that starts it, so an async function,
  /// which cannot hold an [`Env`], makes a window as a synchronous entry does.
  pub fn create_window(options: WindowOptions) -> Call<WindowId> {
    Call::new(Op::Create(options))
  }

  /// The window `id`, as the plugin names it.
  pub const fn window(id: WindowId) -> Window {
    Window { id }
  }
}

/// The future of one window operation.
///
/// The first poll calls the host with the waker of the poll, and the polls
/// after it take the result with `call_take`. A dropped call is cancelled: the
/// UI thread may run the operation still, and its result goes nowhere. The
/// future is of the JS thread alone, so it is not `Send`.
#[must_use = "a call does nothing until it is polled"]
pub struct Call<T> {
  op: Option<Op>,
  token: sys::CallToken,
  ctx: u64,
  // The env of the first poll: the context owns it for its whole life, so a
  // call dropped later still finds the host it came from.
  env: *mut sys::Env,
  done: bool,
  _answer: PhantomData<T>,
}

// The future is never self-referential: a poll may move it out of its pin.
impl<T> Unpin for Call<T> {}

impl<T> Call<T> {
  fn new(op: Op) -> Self {
    Self {
      op: Some(op),
      token: 0,
      ctx: 0,
      env: ptr::null_mut(),
      done: false,
      _answer: PhantomData,
    }
  }
}

impl<T: CallAnswer> Future for Call<T> {
  type Output = Result<T, HostError>;

  fn poll(self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<Self::Output> {
    let this = self.get_mut();
    if this.done {
      return Poll::Ready(Err(HostError::state()));
    }
    if let Some(op) = this.op.take() {
      // The waker names this future from the first call on: the UI thread may
      // complete the operation before the plugin polls again.
      this.env = call_env().unwrap_or_default();
      this.ctx = wake::register(cx.waker());
      return match op.start(this.ctx) {
        Ok(token) => {
          this.token = token;
          Poll::Pending
        }
        Err(error) => {
          this.done = true;
          wake::remove(this.ctx);
          Poll::Ready(Err(error))
        }
      };
    }
    let (env, take) = match take_call() {
      Some(pair) => pair,
      None => {
        this.done = true;
        wake::remove(this.ctx);
        return Poll::Ready(Err(HostError::state()));
      }
    };
    let mut result = empty_result();
    // SAFETY: the env is the one of the poll, and the result is local.
    let status = unsafe { take(env, this.token, &mut result) };
    match status {
      sys::PENDING => {
        // The poll of this turn names the future of the next wake: the same
        // task hands its waker over again, and the table keeps it without a
        // clone where it has it already.
        wake::set(this.ctx, cx.waker());
        Poll::Pending
      }
      sys::OK => {
        this.token = 0;
        this.done = true;
        wake::remove(this.ctx);
        match HostError::of_result(&result) {
          Ok(()) => Poll::Ready(Ok(T::answer(&result))),
          Err(error) => Poll::Ready(Err(error)),
        }
      }
      other => {
        this.done = true;
        wake::remove(this.ctx);
        // A status other than OK names an error: OK is the branch above.
        Poll::Ready(Err(HostError::failed(other)))
      }
    }
  }
}

impl<T> Drop for Call<T> {
  fn drop(&mut self) {
    wake::remove(self.ctx);
    if self.token == 0 {
      return;
    }
    // The env of the first poll names the context of the call: a dropped
    // future cancels its slot even where the drop runs between calls.
    let env = if self.env.is_null() {
      match call_env() {
        Some(env) => env,
        None => return,
      }
    } else {
      self.env
    };
    // The cancel lives while a host is in: the drop reads the static and
    // skips where no host is, for a call that outlived the table of a test.
    let Some(host) = host_table() else {
      return;
    };
    // SAFETY: the env is the one of the call under way, and the token is the
    // one of this future.
    unsafe { (host.call_cancel)(env, self.token) };
  }
}

/// The identity of the caller of the call under way.
fn caller_raw(env: *mut sys::Env) -> Result<Caller, HostError> {
  let get = host_table().ok_or_else(HostError::abi)?.caller_get;
  let mut raw = sys::Caller {
    abi_version: sys::ABI_VERSION,
    struct_size: size_of::<sys::Caller>() as u32,
    kind: sys::CALLER_HOST,
    window_id: 0,
    context: 0,
    token_hi: 0,
    token_lo: 0,
    origin: sys::Str {
      data: ptr::null(),
      len: 0,
    },
  };
  // SAFETY: the env is the one of the call, and the struct is local.
  let status = unsafe { get(env, &mut raw) };
  HostError::of_status(status)?;
  Caller::of(&raw)
}

/// The two calls of a token, where the host of this table has them.
fn take_call() -> Option<(*mut sys::Env, sys::CallTake)> {
  let env = call_env()?;
  let take = host_table()?.call_take;
  Some((env, take))
}

/// A result of the shape of the ABI that names nothing.
fn empty_result() -> sys::CallResult {
  sys::CallResult {
    abi_version: sys::ABI_VERSION,
    struct_size: size_of::<sys::CallResult>() as u32,
    status: sys::OK,
    code: 0,
    window_id: 0,
    generation: 0,
    cap: 0,
    subscription: 0,
    state: sys::WindowState::default(),
    message: sys::Str {
      data: ptr::null(),
      len: 0,
    },
  }
}

impl fmt::Display for Caller {
  fn fmt(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
    write!(
      out,
      "{:?} of {} (window {}, context {})",
      self.kind,
      self.origin,
      self.window_id.to_raw(),
      self.context
    )
  }
}
