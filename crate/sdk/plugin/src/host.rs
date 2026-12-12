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

use core::{
  ffi::c_void,
  fmt,
  future::Future,
  marker::PhantomData,
  mem::size_of,
  pin::Pin,
  ptr,
  slice::from_raw_parts,
  task::{Context, Poll},
};
use std::{
  borrow::Cow,
  error::Error,
  string::String,
  sync::{Arc, Mutex, MutexGuard},
};

use web0_plugin_sys as sys;

use crate::{
  convert::{FromJs, JsType, ToJs},
  entry,
  env::{Env, call_env, enter_call, host_table},
  error::JsError,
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

/// What the platform of this build can do with a window. A shape a build
/// cannot make is refused with [`HostError::Unsupported`], never dropped.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct WindowCapabilities {
  /// More than one window may be there.
  pub multi_window: bool,
  /// No title bar and no border.
  pub frameless: bool,
  /// The desktop shows through where the page paints nothing.
  pub transparent: bool,
  /// Above the windows of the other applications.
  pub on_top: bool,
  /// The window stays out of the task bar.
  pub skip_taskbar: bool,
  /// The mouse may go to the window below.
  pub ignore_mouse: bool,
  /// The moves of the mouse still come while it goes below.
  pub forward_mouse: bool,
  /// The client puts a window where it is told.
  pub move_window: bool,
  /// The system moves a window for the client.
  pub drag: bool,
  /// The window has a tray, or may live in one.
  pub tray: bool,
  /// A window changes its shape after it came up.
  pub live_shape: bool,
  /// A window is shown and hidden after it came up.
  pub show_hide: bool,
}

/// The capabilities of the platform and the bit of each: the one list behind
/// `of` and `bits`.
macro_rules! cap_li {
  ($($field:ident => $bit:path),+ $(,)?) => {
    impl WindowCapabilities {
      #[doc(hidden)]
      #[must_use]
      pub const fn of(bits: u32) -> Self {
        Self { $($field: bits & $bit != 0),+ }
      }

      /// The bits of the capabilities, as the ABI names them.
      #[must_use]
      pub const fn bits(self) -> u32 {
        let mut bits = 0;
        $( if self.$field { bits |= $bit; } )+
        bits
      }
    }
  };
}

cap_li!(
  multi_window => sys::WINCAP_MULTI_WINDOW,
  frameless => sys::WINCAP_FRAMELESS,
  transparent => sys::WINCAP_TRANSPARENT,
  on_top => sys::WINCAP_ON_TOP,
  skip_taskbar => sys::WINCAP_SKIP_TASKBAR,
  ignore_mouse => sys::WINCAP_IGNORE_MOUSE,
  forward_mouse => sys::WINCAP_FORWARD_MOUSE,
  move_window => sys::WINCAP_MOVE,
  drag => sys::WINCAP_DRAG,
  tray => sys::WINCAP_TRAY,
  live_shape => sys::WINCAP_LIVE_SHAPE,
  show_hide => sys::WINCAP_SHOW_HIDE,
);

/// What a window may show.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Trust {
  /// An application window: the app's own pages, and a privileged shape.
  #[default]
  App,
  /// A web window: any URL, and always an ordinary shape.
  Web,
}

abi_li!(
  #[doc(hidden)]
  Trust,
  sys::Trust,
  [
    sys::TRUST_APP => App,
    sys::TRUST_WEB => Web,
  ]
);

/// Where a top level navigation that leaves the trusted origins goes.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Nav {
  /// To the browser of the system.
  #[default]
  External,
  /// Nowhere.
  Deny,
  /// Through.
  Allow,
}

abi_li!(
  #[doc(hidden)]
  Nav,
  sys::Nav,
  [
    sys::NAV_EXTERNAL => External,
    sys::NAV_DENY => Deny,
    sys::NAV_ALLOW => Allow,
  ]
);

/// The preset of the shape of a window: one value stands for a combination of
/// the shape bits, and a switch of [`WindowOptions::shape`] written over it
/// overrides the bit of the preset (1303).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Mode {
  /// Decorated, resizable, in the task bar.
  #[default]
  Normal,
  /// No title bar and no border.
  Frameless,
  /// Frameless, and the desktop shows through.
  Transparent,
  /// Frameless, above the others, and out of the task bar.
  Tool,
  /// Frameless, transparent, above the others, and out of the task bar.
  Pet,
  /// The whole screen.
  Fullscreen,
}

abi_li!(
  #[doc(hidden)]
  Mode,
  sys::Mode,
  [
    sys::MODE_NORMAL => Normal,
    sys::MODE_FRAMELESS => Frameless,
    sys::MODE_TRANSPARENT => Transparent,
    sys::MODE_TOOL => Tool,
    sys::MODE_PET => Pet,
    sys::MODE_FULLSCREEN => Fullscreen,
  ]
);

/// The shape of a window: the bits of it, and the ones the caller wrote. A bit
/// left out of `have` is the shape the window comes up with, not false.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Shape {
  /// The bits, one of the `SHAPE_*` constants.
  pub bits: u32,
  /// The bits the caller wrote.
  pub have: u32,
}

impl Shape {
  /// The shape of every bit in `bits`, and nothing else.
  pub const fn of(bits: u32) -> Self {
    Self {
      bits,
      have: u32::MAX,
    }
  }

  /// No bit written: the shape of the config.
  pub const fn none() -> Self {
    Self { bits: 0, have: 0 }
  }

  /// The same shape with `bit` written, set or cleared.
  #[must_use]
  pub const fn set(mut self, bit: u32, on: bool) -> Self {
    self.have |= bit;
    if on {
      self.bits |= bit;
    } else {
      self.bits &= !bit;
    }
    self
  }
}

/// What `Env::create_window` asks for. A size of `None` is the default of the
/// client, and the position is the middle of the screen unless `origin` says
/// where the content origin goes (1303).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WindowOptions {
  /// The URL the window loads. A path of the site of the app, or a URL.
  pub url: String,
  /// The content size asked for, in points.
  pub size: Option<(u32, u32)>,
  /// What the window may show.
  pub trust: Trust,
  /// Where a navigation that leaves the trusted origins goes.
  pub nav: Nav,
  /// The shape the window comes up with.
  pub shape: Shape,
  /// What a caller with the window in hand may do with it, the bits of the
  /// capability vocabulary of the host (1602). A web window holds none.
  pub cap: u32,
  /// The preset the shape starts from, where one was written (1303).
  pub mode: Option<Mode>,
  /// The least content size, in points.
  pub min_size: Option<(u32, u32)>,
  /// The most content size, in points.
  pub max_size: Option<(u32, u32)>,
  /// The content origin, in screen points. A window of an `origin` does not
  /// center itself.
  pub origin: Option<(i32, i32)>,
  /// The text of the title bar until the page has one of its own.
  pub title: Option<String>,
  /// The color the window shows under the page, packed 0xRRGGBBAA.
  pub background: Option<u32>,
  /// The window stays off the screen; a script shows it after `ready`.
  pub show: bool,
  /// The window this one belongs above, where there is one.
  pub parent: Option<WindowId>,
}

impl WindowOptions {
  /// A window that loads `url`, with the default size and shape.
  pub fn new(url: impl Into<String>) -> Self {
    Self {
      url: url.into(),
      size: None,
      trust: Trust::App,
      nav: Nav::External,
      shape: Shape::none(),
      cap: 0,
      mode: None,
      min_size: None,
      max_size: None,
      origin: None,
      title: None,
      background: None,
      show: true,
      parent: None,
    }
  }

  fn to_sys(&self) -> sys::WindowOptions {
    let (width, height) = self.size.unwrap_or((0, 0));
    let (min_w, min_h) = self.min_size.unwrap_or((0, 0));
    let (max_w, max_h) = self.max_size.unwrap_or((0, 0));
    let (x, y) = self.origin.unwrap_or((0, 0));
    let side = |side: u32| i32::try_from(side).unwrap_or(i32::MAX);
    sys::WindowOptions {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::WindowOptions>() as u32,
      url: sys::Str {
        data: self.url.as_ptr().cast(),
        len: self.url.len(),
      },
      bounds: sys::Rect {
        x: 0,
        y: 0,
        width: side(width),
        height: side(height),
      },
      trust: self.trust.abi(),
      nav: self.nav.abi(),
      shape: self.shape.bits,
      shape_have: self.shape.have,
      cap: self.cap,
      mode: self.mode.map_or(sys::MODE_NORMAL, Mode::abi),
      min_width: side(min_w),
      min_height: side(min_h),
      max_width: side(max_w),
      max_height: side(max_h),
      x,
      y,
      center: i32::from(self.origin.is_none()),
      title: self.title.as_deref().map_or(
        sys::Str {
          data: ptr::null(),
          len: 0,
        },
        str_of,
      ),
      background: self.background.unwrap_or(0),
      has_background: i32::from(self.background.is_some()),
      skip_taskbar: 0,
      show: i32::from(self.show),
      parent: self.parent.map_or(0, WindowId::to_raw),
    }
  }
}

/// A rectangle in screen points: the content area of a window.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Rect {
  /// The left edge, in screen points.
  pub x: i32,
  /// The top edge, in screen points.
  pub y: i32,
  /// The width.
  pub width: i32,
  /// The height.
  pub height: i32,
}

impl Rect {
  const fn of(raw: sys::Rect) -> Self {
    Self {
      x: raw.x,
      y: raw.y,
      width: raw.width,
      height: raw.height,
    }
  }

  const fn to_sys(self) -> sys::Rect {
    sys::Rect {
      x: self.x,
      y: self.y,
      width: self.width,
      height: self.height,
    }
  }
}

/// The text of the ABI, borrowing `text` for the call.
fn str_of(text: &str) -> sys::Str {
  sys::Str {
    data: text.as_ptr().cast(),
    len: text.len(),
  }
}

/// What a window is doing, as the UI thread had it.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ShowState {
  /// On screen, neither minimized nor maximized.
  #[default]
  Normal,
  /// In the task bar.
  Minimized,
  /// As large as the screen keeps it, with its frame.
  Maximized,
  /// The whole screen.
  Fullscreen,
}

abi_li!(
  #[doc(hidden)]
  ShowState,
  sys::Show,
  [
    sys::SHOW_NORMAL => Normal,
    sys::SHOW_MINIMIZED => Minimized,
    sys::SHOW_MAXIMIZED => Maximized,
    sys::SHOW_FULLSCREEN => Fullscreen,
  ]
);

/// The state of a window: its content area, what it is doing, and whether it
/// is above the others and has the focus.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct WindowState {
  /// The content area in screen points.
  pub bounds: Rect,
  /// What the window is doing.
  pub show: ShowState,
  /// The window is above the windows of the other applications.
  pub on_top: bool,
  /// The window has the focus.
  pub focused: bool,
}

impl WindowState {
  const fn of(raw: &sys::WindowState) -> Self {
    Self {
      bounds: Rect::of(raw.bounds),
      show: match ShowState::of(raw.show) {
        Some(show) => show,
        // A show the ABI does not name is the ordinary one.
        None => ShowState::Normal,
      },
      on_top: raw.on_top != 0,
      focused: raw.focused != 0,
    }
  }
}

/// What happened to a window.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WindowEventKind {
  /// The window moved.
  Moved,
  /// The window was resized.
  Resized,
  /// The window took the focus.
  Focused,
  /// The window lost the focus.
  Blurred,
  /// The window closed.
  Closed,
  /// The window was shown.
  Shown,
  /// The window was hidden.
  Hidden,
  /// The first document of the window finished loading (1303).
  Ready,
  /// The window was asked to close; a subscriber of a builtin module may
  /// prevent it.
  Close,
  /// The text of the title bar changed.
  Title,
  /// The page of the window stopped answering.
  Unresponsive,
}

abi_li!(
  /// The kind, as the ABI names it in the mask of `window_on`.
  WindowEventKind,
  sys::EventKind,
  [
    sys::EVENT_MOVED => Moved,
    sys::EVENT_RESIZED => Resized,
    sys::EVENT_FOCUSED => Focused,
    sys::EVENT_BLURRED => Blurred,
    sys::EVENT_CLOSED => Closed,
    sys::EVENT_SHOWN => Shown,
    sys::EVENT_HIDDEN => Hidden,
    sys::EVENT_READY => Ready,
    sys::EVENT_CLOSE => Close,
    sys::EVENT_TITLE => Title,
    sys::EVENT_UNRESPONSIVE => Unresponsive,
  ]
);

/// One event of a window, on the thread of the context that subscribed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct WindowEvent {
  /// What happened.
  pub kind: WindowEventKind,
  /// The window it happened to.
  pub window_id: WindowId,
  /// The generation of the window, which tells it from one that took its id.
  pub generation: u32,
  /// The state of the window at the moment of the event.
  pub state: WindowState,
}

impl WindowEvent {
  fn of(raw: &sys::Event) -> Self {
    Self {
      kind: WindowEventKind::of(raw.kind).unwrap_or(WindowEventKind::Moved),
      window_id: WindowId::from_raw(raw.window_id),
      generation: raw.generation,
      state: WindowState::of(&raw.state),
    }
  }
}

/// The id of a subscription to the events of a window, 0 for none.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Subscription(pub u64);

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

/// What kind of refusal a call of the host answered.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HostErrorKind {
  /// The caller may not do this with the window.
  NotAllowed,
  /// The caller has no window: its frame is gone, or more than one window
  /// could be the one of its origin.
  NoWindow,
  /// The platform cannot do it, or not at runtime.
  Unsupported,
  /// The value is not in a state the call takes: the client is shutting down.
  State,
  /// The call or the resource is closed.
  Closed,
  /// The plugin and this client do not share an ABI.
  Abi,
  /// The args of the call are malformed.
  Arg,
  /// The call is not done yet: the next poll reads it again.
  Pending,
  /// The host answered a status this SDK does not know.
  Status,
}

/// What a window call or a UI task failed with. The message and the code of
/// the host ride along where it gave them; the text of the kind is the one of
/// this SDK where it did not, and costs no allocation.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct HostError {
  /// What kind of refusal the host answered.
  pub kind: HostErrorKind,
  /// The code of the host, 0 where it gave none.
  pub code: i32,
  /// What the host said, or the text of this kind.
  pub message: Cow<'static, str>,
}

// The text of each status, as the host writes it (embed/plugin/status.h): a
// refusal of the host that carries no message of its own reads the same on
// both sides.
const NOT_ALLOWED_TEXT: &str = "the call was refused";
const NO_WINDOW_TEXT: &str = "there is no such window";
const UNSUPPORTED_TEXT: &str = "the platform cannot do that";
const STATE_TEXT: &str = "the call is not possible now";
const CLOSED_TEXT: &str = "the resource is closed";
const ABI_TEXT: &str = "the plugin and this client do not share an ABI";
const ARG_TEXT: &str = "the plugin was given an argument it does not take";
const PENDING_TEXT: &str = "the call is not done yet";

impl HostError {
  /// The refusal of `kind`, with the message of the host or the static text of
  /// the kind.
  fn new(kind: HostErrorKind, code: i32, message: String, text: &'static str) -> Self {
    let message = if message.is_empty() {
      Cow::Borrowed(text)
    } else {
      Cow::Owned(message)
    };
    Self {
      kind,
      code,
      message,
    }
  }

  /// A refusal of this SDK: no host call is behind it.
  fn own(kind: HostErrorKind, text: &'static str) -> Self {
    Self {
      kind,
      code: 0,
      message: Cow::Borrowed(text),
    }
  }

  /// ABI mismatch inside this SDK: no host call is behind it.
  pub(crate) fn abi() -> Self {
    Self::own(HostErrorKind::Abi, ABI_TEXT)
  }

  /// The context of the call is not the one of the host table.
  fn state() -> Self {
    Self::own(HostErrorKind::State, STATE_TEXT)
  }

  /// The kind of the caller, or another argument of the call, is not the one
  /// this ABI reads.
  fn arg() -> Self {
    Self::own(HostErrorKind::Arg, ARG_TEXT)
  }

  /// The one mapping of a status of the host: `OK` answers `Ok(())`, and every
  /// other status answers the error of its kind.
  #[doc(hidden)]
  pub fn of(status: sys::Status, code: i32, message: String) -> Result<(), Self> {
    let (kind, text) = match status {
      sys::OK => return Ok(()),
      sys::ERR_NOT_ALLOWED => (HostErrorKind::NotAllowed, NOT_ALLOWED_TEXT),
      sys::ERR_NO_WINDOW => (HostErrorKind::NoWindow, NO_WINDOW_TEXT),
      sys::ERR_UNSUPPORTED => (HostErrorKind::Unsupported, UNSUPPORTED_TEXT),
      sys::ERR_STATE => (HostErrorKind::State, STATE_TEXT),
      sys::ERR_CLOSED => (HostErrorKind::Closed, CLOSED_TEXT),
      sys::ERR_ABI => (HostErrorKind::Abi, ABI_TEXT),
      sys::ERR_ARG => (HostErrorKind::Arg, ARG_TEXT),
      sys::PENDING => (HostErrorKind::Pending, PENDING_TEXT),
      // An unknown status is a bug of the host: its number and its message are
      // the text, so nothing of the answer is lost.
      other => {
        return Err(Self {
          kind: HostErrorKind::Status,
          code,
          message: Cow::Owned(format!("the host answered status {other}: {message}")),
        });
      }
    };
    Err(Self::new(kind, code, message, text))
  }

  fn of_status(status: sys::Status) -> Result<(), Self> {
    Self::of(status, 0, String::new())
  }

  /// The error of a status a call path reads as a refusal, where `OK` is no
  /// answer of that path.
  pub(crate) fn failed(status: sys::Status) -> Self {
    match Self::of(status, 0, String::new()) {
      Err(error) => error,
      Ok(()) => Self::state(),
    }
  }

  /// The answer of a `call_take`, with the message and the code the host
  /// wrote into the slot.
  fn of_result(result: &sys::CallResult) -> Result<(), Self> {
    let message = if result.message.data.is_null() || result.message.len == 0 {
      String::new()
    } else {
      // SAFETY: the host lends the bytes for the call, and they are UTF-8.
      let bytes = unsafe { from_raw_parts(result.message.data.cast::<u8>(), result.message.len) };
      String::from_utf8_lossy(bytes).into_owned()
    };
    Self::of(result.status, result.code, message)
  }

  /// The code of the host, where it gave one.
  #[must_use]
  pub fn code(&self) -> Option<i32> {
    (self.code != 0).then_some(self.code)
  }
}

impl fmt::Display for HostError {
  fn fmt(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
    out.write_str(&self.message)
  }
}

impl Error for HostError {}

impl From<HostError> for JsError {
  fn from(error: HostError) -> Self {
    let mut js = JsError::error(error.to_string());
    if let Some(code) = error.code() {
      js = js.with_code(code);
    }
    js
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

/// What `Window::set` changes in one round trip: everything it names, and
/// nothing it does not (1303).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct WindowChange {
  /// The content area, in screen points.
  pub bounds: Option<Rect>,
  /// The text of the title bar.
  pub title: Option<String>,
  /// The shape switches, where one was written. They ask for the `win:shape`
  /// capability next to `win:write`, and a caller that lacks either has the
  /// whole call refused.
  pub shape: Option<Shape>,
}

/// The fields of one `window_set` call, as the ABI takes them, owned.
struct SetArgs {
  bounds: Option<sys::Rect>,
  title: Option<sys::Str>,
  bits: u32,
  have: u32,
}

impl SetArgs {
  /// The change the ABI reads, with its pointers into this value.
  fn to_sys(&self) -> sys::WindowChange {
    sys::WindowChange {
      bounds: self.bounds.as_ref().map_or(ptr::null(), ptr::from_ref),
      title: self.title.as_ref().map_or(ptr::null(), ptr::from_ref),
      shape: self.bits,
      shape_have: self.have,
    }
  }
}

impl WindowChange {
  /// The fields the change names, in the shape of the ABI: the one place where
  /// a change becomes a `window_set`.
  fn to_op(&self) -> SetArgs {
    SetArgs {
      bounds: self.bounds.map(Rect::to_sys),
      title: self.title.as_deref().map(str_of),
      bits: self.shape.map_or(0, |shape| shape.bits),
      have: self.shape.map_or(0, |shape| shape.have),
    }
  }
}

/// One window operation, with the values it takes: the first poll hands it to
/// the host, and the waker of the poll names the future until it settles.
enum Op {
  Create(WindowOptions),
  Close(WindowId),
  Show(WindowId),
  Hide(WindowId),
  BoundsGet(WindowId),
  BoundsSet(WindowId, Rect),
  Move(WindowId, i32, i32),
  Drag(WindowId),
  IgnoreMouse(WindowId, bool, bool),
  ShapeSet(WindowId, Shape),
  // The operations of 1303.
  TitleGet(WindowId),
  TitleSet(WindowId, String),
  Focus(WindowId),
  Minimize(WindowId),
  Maximize(WindowId),
  Restore(WindowId),
  Set(WindowId, WindowChange),
}

impl Op {
  /// Hands the operation to the host and answers the token of the call. The
  /// identity of the caller is the one of the context, so nothing of it
  /// crosses the boundary.
  fn start(&self, ctx: u64) -> Result<sys::CallToken, HostError> {
    let env = call_env().ok_or_else(HostError::state)?;
    let window_op = host_table()
      .and_then(|host| host.window_op)
      .ok_or_else(HostError::abi)?;
    let call = sys::Call {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::Call>() as u32,
      waker: wake::abi(ctx),
    };
    let mut token: sys::CallToken = 0;
    // SAFETY: the env is the one of the poll, the values the operation names
    // live until it returns, and the token is local.
    let status = self.post(env, window_op, &call, &mut token);
    HostError::of_status(status)?;
    Ok(token)
  }

  /// The one call of the host: the op of the kind, with the values it names.
  fn post(
    &self,
    env: *mut sys::Env,
    window_op: sys::WindowOpFn,
    call: &sys::Call,
    token: &mut sys::CallToken,
  ) -> sys::Status {
    // The values the op borrows, one of them live until the call returns.
    let options;
    let change;
    let title;
    let mut op = sys::WindowOp {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::WindowOp>() as u32,
      kind: sys::WIN_CLOSE,
      window_id: 0,
      u: sys::WindowOpU { subscription: 0 },
    };
    match self {
      Op::Create(raw) => {
        options = raw.to_sys();
        op.kind = sys::WIN_CREATE;
        op.u = sys::WindowOpU { options: &options };
      }
      Op::Close(id) => {
        op.kind = sys::WIN_CLOSE;
        op.window_id = id.to_raw();
      }
      Op::Show(id) => {
        op.kind = sys::WIN_SHOW;
        op.window_id = id.to_raw();
      }
      Op::Hide(id) => {
        op.kind = sys::WIN_HIDE;
        op.window_id = id.to_raw();
      }
      Op::BoundsGet(id) => {
        op.kind = sys::WIN_BOUNDS_GET;
        op.window_id = id.to_raw();
      }
      Op::BoundsSet(id, bounds) => {
        change = SetArgs {
          bounds: Some(bounds.to_sys()),
          title: None,
          bits: 0,
          have: 0,
        };
        op.kind = sys::WIN_BOUNDS_SET;
        op.window_id = id.to_raw();
        op.u = sys::WindowOpU {
          change: change.to_sys(),
        };
      }
      Op::Move(id, x, y) => {
        op.kind = sys::WIN_MOVE;
        op.window_id = id.to_raw();
        op.u = sys::WindowOpU {
          move_to: sys::WindowMove { x: *x, y: *y },
        };
      }
      Op::Drag(id) => {
        op.kind = sys::WIN_DRAG;
        op.window_id = id.to_raw();
      }
      Op::IgnoreMouse(id, ignore, forward) => {
        op.kind = sys::WIN_IGNORE_MOUSE;
        op.window_id = id.to_raw();
        op.u = sys::WindowOpU {
          ignore_mouse: sys::WindowIgnoreMouse {
            ignore: i32::from(*ignore),
            forward: i32::from(*forward),
          },
        };
      }
      Op::ShapeSet(id, shape) => {
        op.kind = sys::WIN_SHAPE_SET;
        op.window_id = id.to_raw();
        op.u = sys::WindowOpU {
          shape: sys::WindowShape {
            bits: shape.bits,
            have: shape.have,
          },
        };
      }
      Op::TitleGet(id) => {
        op.kind = sys::WIN_TITLE_GET;
        op.window_id = id.to_raw();
      }
      Op::TitleSet(id, text) => {
        title = str_of(text);
        op.kind = sys::WIN_TITLE_SET;
        op.window_id = id.to_raw();
        op.u = sys::WindowOpU { title };
      }
      Op::Focus(id) => {
        op.kind = sys::WIN_FOCUS;
        op.window_id = id.to_raw();
      }
      Op::Minimize(id) => {
        op.kind = sys::WIN_MINIMIZE;
        op.window_id = id.to_raw();
      }
      Op::Maximize(id) => {
        op.kind = sys::WIN_MAXIMIZE;
        op.window_id = id.to_raw();
      }
      Op::Restore(id) => {
        op.kind = sys::WIN_RESTORE;
        op.window_id = id.to_raw();
      }
      Op::Set(id, changed) => {
        change = changed.to_op();
        op.kind = sys::WIN_SET;
        op.window_id = id.to_raw();
        op.u = sys::WindowOpU {
          change: change.to_sys(),
        };
      }
    }
    // SAFETY: the env is the one of the poll, `op` and the values it names
    // live for the call, and the token is the one of this future.
    unsafe { window_op(env, &op, call, token) }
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
      this.ctx = wake::register(cx.waker().clone());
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
        // The poll of this turn names the future of the next wake.
        wake::set(this.ctx, cx.waker().clone());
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
    let Some(cancel) = host_table().and_then(|host| host.call_cancel) else {
      return;
    };
    // SAFETY: the env is the one of the call under way, and the token is the
    // one of this future.
    unsafe { cancel(env, self.token) };
  }
}

/// Where the closure of a UI task leaves its result, shared by the UI thread
/// and the future of the plugin.
type UiOut<R> = Arc<Mutex<Option<Result<R, JsError>>>>;

/// The future of a closure of the plugin on the UI thread.
///
/// The first poll hands the closure to the host; the UI thread runs it where
/// there is no V8 and no host call, and the poll after the wake reads its
/// result. A closure that panics answers an error, and a dropped future leaves
/// the closure to the host, which frees it exactly once.
pub struct RunOnUi<F, R> {
  f: Option<F>,
  out: Option<UiOut<R>>,
  token: sys::CallToken,
  ctx: u64,
  // The env of the first poll, as the one of a [`Call`].
  env: *mut sys::Env,
  done: bool,
}

// The future is never self-referential: a poll may move it out of its pin.
impl<F, R> Unpin for RunOnUi<F, R> {}

/// The block the host of the UI thread owns: the closure, and where the result
/// goes.
#[repr(C)]
struct UiBlock<F, R> {
  f: Option<F>,
  out: UiOut<R>,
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
  let block = unsafe { &mut *data.cast::<UiBlock<F, R>>() };
  let Some(f) = block.f.take() else {
    return sys::ERR_STATE;
  };
  let outcome = entry::guarded_text(f);
  let mut out = lock_or_poison(&block.out);
  match outcome {
    Ok(value) => {
      *out = Some(Ok(value));
      sys::OK
    }
    Err(text) => {
      *out = Some(Err(JsError::error(text)));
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
  // came from `Box::into_raw`.
  let _ = entry::guarded(|| drop(unsafe { Box::from_raw(data.cast::<UiBlock<F, R>>()) }));
}

impl<F, R> RunOnUi<F, R> {
  fn new(f: F) -> Self {
    Self {
      f: Some(f),
      out: None,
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
      let Some(post) = host_table().and_then(|host| host.ui_post) else {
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
      this.ctx = wake::register(cx.waker().clone());
      let out = Arc::new(Mutex::new(None));
      let data = Box::into_raw(Box::new(UiBlock {
        f: Some(f),
        out: Arc::clone(&out),
      }));
      let task = sys::UiTask {
        abi_version: sys::ABI_VERSION,
        struct_size: size_of::<sys::UiTask>() as u32,
        data: data.cast::<c_void>(),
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
        // The host did not take the task: the block is the one of the plugin
        // still, and the closure goes with it.
        this.done = true;
        wake::remove(this.ctx);
        // SAFETY: the block came from `Box::into_raw` just above.
        drop(unsafe { Box::from_raw(data) });
        return Poll::Ready(Err(JsError::from(error)));
      }
      this.token = token;
      this.out = Some(out);
      return Poll::Pending;
    }
    let Some(out) = &this.out else {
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
        wake::set(this.ctx, cx.waker().clone());
        Poll::Pending
      }
      sys::OK => {
        this.token = 0;
        this.done = true;
        wake::remove(this.ctx);
        match lock_or_poison(out).take() {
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
    let Some(cancel) = host_table().and_then(|host| host.call_cancel) else {
      return;
    };
    // SAFETY: the env is the one of the call under way, and the token is the
    // one of this future.
    unsafe { cancel(env, self.token) };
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
      .and_then(|host| host.window_cap)
      .ok_or_else(|| JsError::from(HostError::abi()))?;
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

  fn subscribe<F>(&self, id: WindowId, kind_mask: u32, cb: F) -> Result<Subscription, JsError>
  where
    F: FnMut(&WindowEvent) + 'static,
  {
    let window_op = host_table()
      .and_then(|host| host.window_op)
      .ok_or_else(|| JsError::from(HostError::abi()))?;
    let data = Box::into_raw(Box::new(cb));
    let mut subscription: u64 = 0;
    let mut token: sys::CallToken = 0;
    let op = sys::WindowOp {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::WindowOp>() as u32,
      kind: sys::WIN_ON,
      window_id: id.to_raw(),
      u: sys::WindowOpU {
        on: sys::WindowOn {
          kind_mask,
          cb: Some(event_cb::<F>),
          data: data.cast::<c_void>(),
          drop: Some(event_drop::<F>),
          out_subscription: &mut subscription,
        },
      },
    };
    // SAFETY: the env is the one of the call, the op and the callback block
    // live for it, and the token is local.
    let status = unsafe { window_op(self.raw(), &op, ptr::null(), &mut token) };
    if let Err(error) = HostError::of_status(status) {
      // The host did not take the callback block: it is the one of the plugin
      // still.
      // SAFETY: the block came from `Box::into_raw` just above.
      drop(unsafe { Box::from_raw(data) });
      return Err(JsError::from(error));
    }
    Ok(Subscription(subscription))
  }

  fn unsubscribe(&self, subscription: Subscription) -> Result<(), JsError> {
    if subscription.0 == 0 {
      return Ok(());
    }
    let window_op = host_table()
      .and_then(|host| host.window_op)
      .ok_or_else(|| JsError::from(HostError::abi()))?;
    let op = sys::WindowOp {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::WindowOp>() as u32,
      kind: sys::WIN_OFF,
      window_id: 0,
      u: sys::WindowOpU {
        subscription: subscription.0,
      },
    };
    let mut token: sys::CallToken = 0;
    // SAFETY: the env is the one of the call, the op lives for it, and the
    // token is local.
    let status = unsafe { window_op(self.raw(), &op, ptr::null(), &mut token) };
    HostError::of_status(status).map_err(JsError::from)
  }
}

/// The callback of a subscription: it runs on the thread of the context, in
/// the scope of its env, and a panic of the closure is caught here.
unsafe extern "C" fn event_cb<F>(
  raw_env: *mut sys::Env,
  data: *mut c_void,
  event: *const sys::Event,
) where
  F: FnMut(&WindowEvent),
{
  if data.is_null() || event.is_null() {
    return;
  }
  // SAFETY: the host calls the callback with the block of `subscribe`, on the
  // thread of the context.
  let cb = unsafe { &mut *data.cast::<F>() };
  // A handle the callback drops finds the env of the call under way.
  let _call = enter_call(raw_env);
  // SAFETY: the event is the one the host passed, and it lives for the call.
  let event = WindowEvent::of(unsafe { &*event });
  let _ = entry::guarded(|| cb(&event));
}

/// Frees the block of a subscription, once: when the plugin stops it, when the
/// window closes, or when the context goes.
unsafe extern "C" fn event_drop<F>(data: *mut c_void) {
  if data.is_null() {
    return;
  }
  // SAFETY: the host drops the block of `subscribe` once, and it came from
  // `Box::into_raw`.
  let _ = entry::guarded(|| drop(unsafe { Box::from_raw(data.cast::<F>()) }));
}

/// The wakers of the calls of the plugin: the UI thread wakes one from
/// whatever thread it runs on, and an id never names two futures.
mod wake {
  use core::task::Waker;
  use std::sync::{Mutex, MutexGuard};

  use web0_plugin_sys as sys;

  use crate::entry;

  /// One slot of the table: the generation of its id, and the waker of the
  /// future the id names.
  struct Slot {
    generation: u32,
    waker: Option<Waker>,
  }

  /// A slab of slots and the indexes that are free: a call takes a slot and
  /// gives it back, so the table stays as long as the most calls in flight.
  struct Table {
    slot_li: Vec<Slot>,
    free_li: Vec<u32>,
  }

  fn table() -> &'static Mutex<Table> {
    static TABLE: Mutex<Table> = Mutex::new(Table {
      slot_li: Vec::new(),
      free_li: Vec::new(),
    });
    &TABLE
  }

  fn lock() -> MutexGuard<'static, Table> {
    table().lock().unwrap_or_else(|poison| poison.into_inner())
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

  /// The id of a new waker, never 0 and never given twice.
  pub fn register(waker: Waker) -> u64 {
    let mut table = lock();
    let index = match table.free_li.pop() {
      Some(index) => index,
      // The index of a table of more than 2^32 live calls: no process reaches
      // it, and the cast keeps the table of one word per slot.
      None => {
        table.slot_li.push(Slot {
          generation: 0,
          waker: None,
        });
        (table.slot_li.len() - 1) as u32
      }
    };
    let slot = &mut table.slot_li[index as usize];
    slot.generation = slot.generation.wrapping_add(1);
    slot.waker = Some(waker);
    id_of(index, slot.generation)
  }

  /// The waker of the poll under way names the future from now on.
  pub fn set(id: u64, waker: Waker) {
    let Some((index, generation)) = slot_of(id) else {
      return;
    };
    let mut table = lock();
    let Some(slot) = table.slot_li.get_mut(index as usize) else {
      return;
    };
    if slot.generation == generation && slot.waker.is_some() {
      slot.waker = Some(waker);
    }
  }

  /// Forgets the waker of `id` and gives its slot back, once.
  pub fn remove(id: u64) {
    let Some((index, generation)) = slot_of(id) else {
      return;
    };
    let mut table = lock();
    let taken = {
      let Some(slot) = table.slot_li.get_mut(index as usize) else {
        return;
      };
      if slot.generation != generation {
        return;
      }
      slot.waker.take().is_some()
    };
    if taken {
      table.free_li.push(index);
    }
  }

  /// The wake of a call, from any thread: the future of `ctx` is polled again,
  /// and a ctx that went wakes nothing. The waker of the plugin may panic, so
  /// it runs under the guard of an entry.
  unsafe extern "C" fn wake_of(ctx: u64) {
    let waker = {
      let table = lock();
      let Some((index, generation)) = slot_of(ctx) else {
        return;
      };
      let Some(slot) = table.slot_li.get(index as usize) else {
        return;
      };
      if slot.generation != generation {
        return;
      }
      slot.waker.clone()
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

/// The lock of a block of the plugin: a panic of a holder poisons it, and the
/// value it wrote is still the one the other side reads.
fn lock_or_poison<T>(lock: &Mutex<T>) -> MutexGuard<'_, T> {
  lock.lock().unwrap_or_else(|poison| poison.into_inner())
}

/// The identity of the caller of the call under way.
fn caller_raw(env: *mut sys::Env) -> Result<Caller, HostError> {
  let get = host_table()
    .and_then(|host| host.caller_get)
    .ok_or_else(HostError::abi)?;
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
  let take = host_table()?.call_take?;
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
