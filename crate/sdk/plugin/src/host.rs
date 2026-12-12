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
//! # async fn demo(env: &Env<'_>) -> Result<(), JsError> {
//! let window = env.create_window(WindowOptions::new("index.html")).await?;
//! env.window(window).show().await?;
//! let state = env.window(window).bounds().await?;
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
  mem::{offset_of, size_of},
  pin::Pin,
  ptr,
  slice::from_raw_parts,
  task::{Context, Poll},
};
use std::{
  string::String,
  sync::{Arc, Mutex, MutexGuard},
};

use web0_plugin_sys as sys;

use crate::{
  entry,
  env::{Env, call_env, enter_call, host_table},
  error::JsError,
};

// The end of each entry of the window group in the table of the host: a table
// that ends before one of them answers HostError::Abi to that entry, and no
// byte past the end of the table is read. A host of 0x00010005 passes a table
// that ends at `spawn_blocking`, which is every one of these.
const END_CALLER_GET: usize = sys::field_end::<sys::CallerGet>(offset_of!(sys::Host, caller_get));
const END_WINDOW_CAP: usize = sys::field_end::<sys::WindowCap>(offset_of!(sys::Host, window_cap));
const END_WINDOW_CREATE: usize =
  sys::field_end::<sys::WindowCreate>(offset_of!(sys::Host, window_create));
const END_WINDOW_CLOSE: usize =
  sys::field_end::<sys::WindowClose>(offset_of!(sys::Host, window_close));
const END_WINDOW_SHOW: usize =
  sys::field_end::<sys::WindowShow>(offset_of!(sys::Host, window_show));
const END_WINDOW_HIDE: usize =
  sys::field_end::<sys::WindowHide>(offset_of!(sys::Host, window_hide));
const END_WINDOW_BOUNDS_GET: usize =
  sys::field_end::<sys::WindowBoundsGet>(offset_of!(sys::Host, window_bounds_get));
const END_WINDOW_BOUNDS_SET: usize =
  sys::field_end::<sys::WindowBoundsSet>(offset_of!(sys::Host, window_bounds_set));
const END_WINDOW_MOVE: usize =
  sys::field_end::<sys::WindowMove>(offset_of!(sys::Host, window_move));
const END_WINDOW_DRAG: usize =
  sys::field_end::<sys::WindowDrag>(offset_of!(sys::Host, window_drag));
const END_WINDOW_IGNORE_MOUSE: usize =
  sys::field_end::<sys::WindowIgnoreMouse>(offset_of!(sys::Host, window_ignore_mouse));
const END_WINDOW_SHAPE_SET: usize =
  sys::field_end::<sys::WindowShapeSet>(offset_of!(sys::Host, window_shape_set));
const END_WINDOW_ON: usize = sys::field_end::<sys::WindowOn>(offset_of!(sys::Host, window_on));
const END_WINDOW_OFF: usize = sys::field_end::<sys::WindowOff>(offset_of!(sys::Host, window_off));
const END_UI_POST: usize = sys::field_end::<sys::UiPost>(offset_of!(sys::Host, ui_post));
const END_CALL_TAKE: usize = sys::field_end::<sys::CallTake>(offset_of!(sys::Host, call_take));
const END_CALL_CANCEL: usize =
  sys::field_end::<sys::CallCancel>(offset_of!(sys::Host, call_cancel));
// The operations of 0x00010008 (1303), past the callbacks of 0308: a host of
// that minor answers HostError::Abi to every one of these.
const END_WINDOW_TITLE_GET: usize =
  sys::field_end::<sys::WindowTitleGet>(offset_of!(sys::Host, window_title_get));
const END_WINDOW_TITLE_SET: usize =
  sys::field_end::<sys::WindowTitleSet>(offset_of!(sys::Host, window_title_set));
const END_WINDOW_FOCUS: usize =
  sys::field_end::<sys::WindowFocus>(offset_of!(sys::Host, window_focus));
const END_WINDOW_MINIMIZE: usize =
  sys::field_end::<sys::WindowMinimize>(offset_of!(sys::Host, window_minimize));
const END_WINDOW_MAXIMIZE: usize =
  sys::field_end::<sys::WindowMaximize>(offset_of!(sys::Host, window_maximize));
const END_WINDOW_RESTORE: usize =
  sys::field_end::<sys::WindowRestore>(offset_of!(sys::Host, window_restore));
const END_WINDOW_SET: usize = sys::field_end::<sys::WindowSet>(offset_of!(sys::Host, window_set));

/// One entry of the window group of the host table. A table that ends before
/// the entry answers [`HostError::Abi`]: the field past its end is never read.
fn window_entry<F: Copy>(
  host: &'static sys::Host,
  end: usize,
  read: impl FnOnce(&'static sys::Host) -> Option<F>,
) -> Result<F, HostError> {
  if (host.struct_size as usize) < end {
    return Err(HostError::abi());
  }
  read(host).ok_or_else(HostError::abi)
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
  /// A kind this ABI does not name: the host of a newer version.
  Unknown,
}

impl CallerKind {
  const fn of(kind: sys::CallerKind) -> Self {
    match kind {
      sys::CALLER_HOST => CallerKind::Host,
      sys::CALLER_PAGE => CallerKind::Page,
      sys::CALLER_WORKER => CallerKind::Worker,
      _ => CallerKind::Unknown,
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
  /// The window the host had in hand, 0 where it had none.
  pub window_id: i64,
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
  fn of(raw: &sys::Caller) -> Self {
    let origin = if raw.origin.data.is_null() || raw.origin.len == 0 {
      String::new()
    } else {
      // SAFETY: the host lends the bytes for the call, and they are UTF-8.
      let bytes = unsafe { from_raw_parts(raw.origin.data.cast::<u8>(), raw.origin.len) };
      String::from_utf8_lossy(bytes).into_owned()
    };
    Self {
      kind: CallerKind::of(raw.kind),
      window_id: raw.window_id,
      context: raw.context,
      token_hi: raw.token_hi,
      token_lo: raw.token_lo,
      origin,
    }
  }

  fn to_sys(&self) -> sys::Caller {
    sys::Caller {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::Caller>() as u32,
      kind: match self.kind {
        CallerKind::Host => sys::CALLER_HOST,
        CallerKind::Page => sys::CALLER_PAGE,
        CallerKind::Worker => sys::CALLER_WORKER,
        CallerKind::Unknown => sys::CALLER_HOST,
      },
      window_id: self.window_id,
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

impl WindowCapabilities {
  const fn of(bits: u32) -> Self {
    const fn has(bits: u32, bit: u32) -> bool {
      bits & bit != 0
    }
    Self {
      multi_window: has(bits, sys::WINCAP_MULTI_WINDOW),
      frameless: has(bits, sys::WINCAP_FRAMELESS),
      transparent: has(bits, sys::WINCAP_TRANSPARENT),
      on_top: has(bits, sys::WINCAP_ON_TOP),
      skip_taskbar: has(bits, sys::WINCAP_SKIP_TASKBAR),
      ignore_mouse: has(bits, sys::WINCAP_IGNORE_MOUSE),
      forward_mouse: has(bits, sys::WINCAP_FORWARD_MOUSE),
      move_window: has(bits, sys::WINCAP_MOVE),
      drag: has(bits, sys::WINCAP_DRAG),
      tray: has(bits, sys::WINCAP_TRAY),
      live_shape: has(bits, sys::WINCAP_LIVE_SHAPE),
      show_hide: has(bits, sys::WINCAP_SHOW_HIDE),
    }
  }
}

/// What a window may show.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Trust {
  /// An application window: the app's own pages, and a privileged shape.
  #[default]
  App,
  /// A web window: any URL, and always an ordinary shape.
  Web,
}

impl Trust {
  const fn abi(self) -> sys::Trust {
    match self {
      Trust::App => sys::TRUST_APP,
      Trust::Web => sys::TRUST_WEB,
    }
  }
}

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

impl Nav {
  const fn abi(self) -> sys::Nav {
    match self {
      Nav::External => sys::NAV_EXTERNAL,
      Nav::Deny => sys::NAV_DENY,
      Nav::Allow => sys::NAV_ALLOW,
    }
  }
}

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

impl Mode {
  const fn abi(self) -> sys::Mode {
    match self {
      Mode::Normal => sys::MODE_NORMAL,
      Mode::Frameless => sys::MODE_FRAMELESS,
      Mode::Transparent => sys::MODE_TRANSPARENT,
      Mode::Tool => sys::MODE_TOOL,
      Mode::Pet => sys::MODE_PET,
      Mode::Fullscreen => sys::MODE_FULLSCREEN,
    }
  }
}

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
      title: match &self.title {
        Some(title) => sys::Str {
          data: title.as_ptr().cast(),
          len: title.len(),
        },
        None => sys::Str {
          data: ptr::null(),
          len: 0,
        },
      },
      background: self.background.unwrap_or(0),
      has_background: i32::from(self.background.is_some()),
      skip_taskbar: 0,
      show: i32::from(self.show),
      parent: self.parent.unwrap_or(0),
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

impl ShowState {
  const fn of(show: sys::Show) -> Self {
    match show {
      sys::SHOW_MINIMIZED => ShowState::Minimized,
      sys::SHOW_MAXIMIZED => ShowState::Maximized,
      sys::SHOW_FULLSCREEN => ShowState::Fullscreen,
      _ => ShowState::Normal,
    }
  }
}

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
      show: ShowState::of(raw.show),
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

impl WindowEventKind {
  const fn of(kind: sys::EventKind) -> Self {
    match kind {
      sys::EVENT_RESIZED => WindowEventKind::Resized,
      sys::EVENT_FOCUSED => WindowEventKind::Focused,
      sys::EVENT_BLURRED => WindowEventKind::Blurred,
      sys::EVENT_CLOSED => WindowEventKind::Closed,
      sys::EVENT_SHOWN => WindowEventKind::Shown,
      sys::EVENT_HIDDEN => WindowEventKind::Hidden,
      sys::EVENT_READY => WindowEventKind::Ready,
      sys::EVENT_CLOSE => WindowEventKind::Close,
      sys::EVENT_TITLE => WindowEventKind::Title,
      sys::EVENT_UNRESPONSIVE => WindowEventKind::Unresponsive,
      _ => WindowEventKind::Moved,
    }
  }

  /// The kind, as the ABI names it in the mask of `window_on`.
  #[must_use]
  pub const fn abi(self) -> sys::EventKind {
    match self {
      WindowEventKind::Moved => sys::EVENT_MOVED,
      WindowEventKind::Resized => sys::EVENT_RESIZED,
      WindowEventKind::Focused => sys::EVENT_FOCUSED,
      WindowEventKind::Blurred => sys::EVENT_BLURRED,
      WindowEventKind::Closed => sys::EVENT_CLOSED,
      WindowEventKind::Shown => sys::EVENT_SHOWN,
      WindowEventKind::Hidden => sys::EVENT_HIDDEN,
      WindowEventKind::Ready => sys::EVENT_READY,
      WindowEventKind::Close => sys::EVENT_CLOSE,
      WindowEventKind::Title => sys::EVENT_TITLE,
      WindowEventKind::Unresponsive => sys::EVENT_UNRESPONSIVE,
    }
  }
}

// The kinds of `window_on`, as the mask of the call.
pub use web0_plugin_sys::{
  EVENT_ALL, EVENT_BLURRED, EVENT_CLOSE, EVENT_CLOSED, EVENT_FOCUSED, EVENT_HIDDEN, EVENT_MOVED,
  EVENT_READY, EVENT_RESIZED, EVENT_SHOWN, EVENT_TITLE, EVENT_UNRESPONSIVE,
};

/// One event of a window, on the thread of the context that subscribed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct WindowEvent {
  /// What happened.
  pub kind: WindowEventKind,
  /// The window it happened to.
  pub window_id: i64,
  /// The generation of the window, which tells it from one that took its id.
  pub generation: u32,
  /// The state of the window at the moment of the event.
  pub state: WindowState,
}

impl WindowEvent {
  fn of(raw: &sys::Event) -> Self {
    Self {
      kind: WindowEventKind::of(raw.kind),
      window_id: raw.window_id,
      generation: raw.generation,
      state: WindowState::of(&raw.state),
    }
  }
}

/// The id of a subscription to the events of a window, 0 for none.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Subscription(pub u64);

/// The id of a window of the client.
pub type WindowId = i64;

/// What a window call or a UI task failed with. The message and the code of
/// the host ride along where it gave them; the text of the kind is the one of
/// this SDK where it did not.
#[derive(Clone, Debug, PartialEq, Eq, thiserror::Error)]
pub enum HostError {
  /// The caller may not do this with the window.
  #[error("{message}")]
  NotAllowed {
    /// What the host said, or the text of this kind.
    message: String,
    /// The code of the host, 0 where it gave none.
    code: i32,
  },
  /// The caller has no window: its frame is gone, or more than one window
  /// could be the one of its origin.
  #[error("{message}")]
  NoWindow {
    /// What the host said, or the text of this kind.
    message: String,
    /// The code of the host, 0 where it gave none.
    code: i32,
  },
  /// The platform cannot do it, or not at runtime.
  #[error("{message}")]
  Unsupported {
    /// What the host said, or the text of this kind.
    message: String,
    /// The code of the host, 0 where it gave none.
    code: i32,
  },
  /// The value is not in a state the call takes: the client is shutting down.
  #[error("{message}")]
  State {
    /// What the host said, or the text of this kind.
    message: String,
    /// The code of the host, 0 where it gave none.
    code: i32,
  },
  /// The call or the resource is closed.
  #[error("{message}")]
  Closed {
    /// What the host said, or the text of this kind.
    message: String,
    /// The code of the host, 0 where it gave none.
    code: i32,
  },
  /// The plugin and this client do not share an ABI: a pre-0x00010006 host
  /// has no window group in its table.
  #[error("{message}")]
  Abi {
    /// What the host said, or the text of this kind.
    message: String,
    /// The code of the host, 0 where it gave none.
    code: i32,
  },
  /// The args of the call are malformed.
  #[error("{message}")]
  Arg {
    /// What the host said, or the text of this kind.
    message: String,
    /// The code of the host, 0 where it gave none.
    code: i32,
  },
  /// The call is not done yet: the next poll reads it again.
  #[error("the call is not done yet")]
  Pending,
  /// The host answered a status this SDK does not know.
  #[error("the host answered status {status}: {message}")]
  Status {
    /// The status of the host.
    status: sys::Status,
    /// What the host said.
    message: String,
    /// The code of the host.
    code: i32,
  },
}

const NOT_ALLOWED_TEXT: &str = "the caller may not do this with the window";
const NO_WINDOW_TEXT: &str = "no window is the one of the caller";
const UNSUPPORTED_TEXT: &str = "the platform cannot do that";
const STATE_TEXT: &str = "the value is not in a state the call takes";
const CLOSED_TEXT: &str = "the call is closed";
const ABI_TEXT: &str = "the plugin and this client do not share an ABI";
const ARG_TEXT: &str = "the call is malformed";

impl HostError {
  /// The text of the host, or the one of this kind where it gave none.
  fn text(message: String, fallback: &str) -> String {
    if message.is_empty() {
      fallback.to_owned()
    } else {
      message
    }
  }

  /// ABI mismatch inside this SDK: no host call is behind it.
  fn abi() -> Self {
    Self::Abi {
      message: ABI_TEXT.to_owned(),
      code: 0,
    }
  }

  /// The context of the call is not the one of the host table.
  fn state() -> Self {
    Self::State {
      message: STATE_TEXT.to_owned(),
      code: 0,
    }
  }

  fn of(status: sys::Status, code: i32, message: String) -> Option<Self> {
    match status {
      sys::OK => None,
      sys::ERR_NOT_ALLOWED => Some(Self::NotAllowed {
        message: Self::text(message, NOT_ALLOWED_TEXT),
        code,
      }),
      sys::ERR_NO_WINDOW => Some(Self::NoWindow {
        message: Self::text(message, NO_WINDOW_TEXT),
        code,
      }),
      sys::ERR_UNSUPPORTED => Some(Self::Unsupported {
        message: Self::text(message, UNSUPPORTED_TEXT),
        code,
      }),
      sys::ERR_STATE => Some(Self::State {
        message: Self::text(message, STATE_TEXT),
        code,
      }),
      sys::ERR_CLOSED => Some(Self::Closed {
        message: Self::text(message, CLOSED_TEXT),
        code,
      }),
      sys::ERR_ABI => Some(Self::Abi {
        message: Self::text(message, ABI_TEXT),
        code,
      }),
      sys::ERR_ARG => Some(Self::Arg {
        message: Self::text(message, ARG_TEXT),
        code,
      }),
      sys::PENDING => Some(Self::Pending),
      other => Some(Self::Status {
        status: other,
        message,
        code,
      }),
    }
  }

  fn of_status(status: sys::Status) -> Option<Self> {
    Self::of(status, 0, String::new())
  }

  /// The answer of a `call_take`, with the message and the code the host
  /// wrote into the slot.
  fn of_result(result: &sys::CallResult) -> Option<Self> {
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
    let code = match self {
      Self::Pending => return None,
      Self::NotAllowed { code, .. }
      | Self::NoWindow { code, .. }
      | Self::Unsupported { code, .. }
      | Self::State { code, .. }
      | Self::Closed { code, .. }
      | Self::Abi { code, .. }
      | Self::Arg { code, .. }
      | Self::Status { code, .. } => *code,
    };
    (code != 0).then_some(code)
  }
}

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
    result.window_id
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
  /// Hands the operation to the host and answers the token of the call.
  fn start(&self, ctx: u64) -> Result<sys::CallToken, HostError> {
    let env = call_env().ok_or_else(HostError::state)?;
    let host = host_table().ok_or_else(HostError::state)?;
    let caller_own = caller_raw(env)?;
    // The origin of the caller stays alive until the operation returns: the
    // C caller borrows its bytes.
    let caller = caller_own.to_sys();
    let call = sys::Call {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::Call>() as u32,
      waker: wake::abi(ctx),
    };
    let mut token: sys::CallToken = 0;
    // SAFETY: the env is the one of the poll, the caller and the values live
    // for the call, and the token is local.
    let status = unsafe {
      match self {
        Op::Create(options) => {
          let create = window_entry(host, END_WINDOW_CREATE, |host| host.window_create)?;
          create(env, &caller, &options.to_sys(), &call, &mut token)
        }
        Op::Close(id) => window_entry(host, END_WINDOW_CLOSE, |host| host.window_close)?(
          env, &caller, *id, &call, &mut token,
        ),
        Op::Show(id) => window_entry(host, END_WINDOW_SHOW, |host| host.window_show)?(
          env, &caller, *id, &call, &mut token,
        ),
        Op::Hide(id) => window_entry(host, END_WINDOW_HIDE, |host| host.window_hide)?(
          env, &caller, *id, &call, &mut token,
        ),
        Op::BoundsGet(id) => {
          window_entry(host, END_WINDOW_BOUNDS_GET, |host| host.window_bounds_get)?(
            env, &caller, *id, &call, &mut token,
          )
        }
        Op::BoundsSet(id, bounds) => {
          let bounds = sys::Rect {
            x: bounds.x,
            y: bounds.y,
            width: bounds.width,
            height: bounds.height,
          };
          window_entry(host, END_WINDOW_BOUNDS_SET, |host| host.window_bounds_set)?(
            env, &caller, *id, &bounds, &call, &mut token,
          )
        }
        Op::Move(id, x, y) => window_entry(host, END_WINDOW_MOVE, |host| host.window_move)?(
          env, &caller, *id, *x, *y, &call, &mut token,
        ),
        Op::Drag(id) => window_entry(host, END_WINDOW_DRAG, |host| host.window_drag)?(
          env, &caller, *id, &call, &mut token,
        ),
        Op::IgnoreMouse(id, ignore, forward) => {
          window_entry(host, END_WINDOW_IGNORE_MOUSE, |host| {
            host.window_ignore_mouse
          })?(
            env,
            &caller,
            *id,
            i32::from(*ignore),
            i32::from(*forward),
            &call,
            &mut token,
          )
        }
        Op::ShapeSet(id, shape) => {
          window_entry(host, END_WINDOW_SHAPE_SET, |host| host.window_shape_set)?(
            env, &caller, *id, shape.bits, shape.have, &call, &mut token,
          )
        }
        Op::TitleGet(id) => {
          window_entry(host, END_WINDOW_TITLE_GET, |host| host.window_title_get)?(
            env, &caller, *id, &call, &mut token,
          )
        }
        Op::TitleSet(id, title) => {
          let text = sys::Str {
            data: title.as_ptr().cast(),
            len: title.len(),
          };
          window_entry(host, END_WINDOW_TITLE_SET, |host| host.window_title_set)?(
            env, &caller, *id, text, &call, &mut token,
          )
        }
        Op::Focus(id) => window_entry(host, END_WINDOW_FOCUS, |host| host.window_focus)?(
          env, &caller, *id, &call, &mut token,
        ),
        Op::Minimize(id) => window_entry(host, END_WINDOW_MINIMIZE, |host| host.window_minimize)?(
          env, &caller, *id, &call, &mut token,
        ),
        Op::Maximize(id) => window_entry(host, END_WINDOW_MAXIMIZE, |host| host.window_maximize)?(
          env, &caller, *id, &call, &mut token,
        ),
        Op::Restore(id) => window_entry(host, END_WINDOW_RESTORE, |host| host.window_restore)?(
          env, &caller, *id, &call, &mut token,
        ),
        Op::Set(id, change) => {
          let bounds = change.bounds.map(|rect| sys::Rect {
            x: rect.x,
            y: rect.y,
            width: rect.width,
            height: rect.height,
          });
          let title = change.title.as_ref().map(|text| sys::Str {
            data: text.as_ptr().cast(),
            len: text.len(),
          });
          let (bits, have) = change
            .shape
            .map_or((0, 0), |shape| (shape.bits, shape.have));
          window_entry(host, END_WINDOW_SET, |host| host.window_set)?(
            env,
            &caller,
            *id,
            bounds
              .as_ref()
              .map_or(ptr::null(), |rect| rect as *const sys::Rect),
            title
              .as_ref()
              .map_or(ptr::null(), |text| text as *const sys::Str),
            bits,
            have,
            &call,
            &mut token,
          )
        }
      }
    };
    match HostError::of_status(status) {
      None => Ok(token),
      Some(error) => Err(error),
    }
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
          None => Poll::Ready(Ok(T::answer(&result))),
          Some(error) => Poll::Ready(Err(error)),
        }
      }
      other => {
        this.done = true;
        wake::remove(this.ctx);
        Poll::Ready(Err(HostError::of_status(other).unwrap_or(
          HostError::Status {
            status: other,
            message: String::new(),
            code: 0,
          },
        )))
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
    let Some(host) = host_table() else {
      return;
    };
    let Ok(cancel) = window_entry(host, END_CALL_CANCEL, |host| host.call_cancel) else {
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
        return Poll::Ready(Err(JsError::error("the context is gone")));
      };
      this.env = env;
      let Some(host) = host_table() else {
        this.done = true;
        return Poll::Ready(Err(JsError::error("the host is gone")));
      };
      let post = match window_entry(host, END_UI_POST, |host| host.ui_post) {
        Ok(post) => post,
        Err(error) => {
          this.done = true;
          return Poll::Ready(Err(JsError::from(error)));
        }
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
      if let Some(error) = HostError::of_status(status) {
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
          None => Poll::Ready(Err(JsError::from(
            HostError::of_result(&result).unwrap_or_else(HostError::state),
          ))),
        }
      }
      other => {
        this.done = true;
        wake::remove(this.ctx);
        Poll::Ready(Err(JsError::from(HostError::of_status(other).unwrap_or(
          HostError::Status {
            status: other,
            message: String::new(),
            code: 0,
          },
        ))))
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
    let Some(host) = host_table() else {
      return;
    };
    let Ok(cancel) = window_entry(host, END_CALL_CANCEL, |host| host.call_cancel) else {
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
#[derive(Clone, Copy)]
pub struct Window {
  id: WindowId,
}

impl Window {
  /// The id of the window.
  #[must_use]
  pub const fn id(self) -> WindowId {
    self.id
  }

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
  pub fn on<F>(self, kind_mask: u32, cb: F) -> Result<Subscription, JsError>
  where
    F: FnMut(&WindowEvent) + 'static,
  {
    with_env(|env| env.subscribe(self.id, kind_mask, cb))
      .unwrap_or_else(|| Err(JsError::from(HostError::state())))
  }

  /// Stops the events of a subscription.
  pub fn off(self, subscription: Subscription) {
    let _ = with_env(|env| env.unsubscribe(subscription));
  }
}

/// The identity the host filled for the context of the call under way: the main
/// script speaks for the application, a frame for the window it is the page of,
/// and a worker for the window of its origin.
///
/// # Errors
///
/// The host of this ABI has no identity, or answers one this SDK refuses.
pub fn caller() -> Result<Caller, JsError> {
  with_env(|env| env.caller()).unwrap_or_else(|| Err(JsError::from(HostError::state())))
}

/// What the platform of this build can do with a window. A cached snapshot: the
/// UI thread checks again.
///
/// # Errors
///
/// The host of this ABI has no capability snapshot.
pub fn capabilities() -> Result<WindowCapabilities, JsError> {
  with_env(|env| env.capabilities()).unwrap_or_else(|| Err(JsError::from(HostError::state())))
}

/// Makes a window. The UI thread checks the identity and the capability of the
/// caller again: a window gets no more than the caller holds.
pub fn create_window(options: WindowOptions) -> Call<WindowId> {
  Call::new(Op::Create(options))
}

/// The window `id`, as the plugin names it.
pub const fn window(id: WindowId) -> Window {
  Window { id }
}

/// Runs `f` on the UI thread, where there is no V8 and no host call, and answers
/// its result here once it ran. The closure and the result are `Send`: no value
/// of the isolate goes with them.
pub fn run_on_ui<F, R>(f: F) -> RunOnUi<F, R>
where
  F: FnOnce() -> R + Send + 'static,
  R: Send + 'static,
{
  RunOnUi::new(f)
}

impl<'scope> Env<'scope> {
  /// The identity of this context.
  ///
  /// # Errors
  ///
  /// The host of this ABI has no identity, or answers one this SDK refuses.
  pub fn caller(&self) -> Result<Caller, JsError> {
    caller_raw(self.raw()).map_err(JsError::from)
  }

  /// What the platform of this build can do with a window.
  ///
  /// # Errors
  ///
  /// The host of this ABI has no capability snapshot.
  pub fn capabilities(&self) -> Result<WindowCapabilities, JsError> {
    let Some(host) = host_table() else {
      return Err(JsError::from(HostError::state()));
    };
    let cap = window_entry(host, END_WINDOW_CAP, |host| host.window_cap).map_err(JsError::from)?;
    let mut bits = 0;
    // SAFETY: the env is the one of the call, and the bits are local.
    let status = unsafe { cap(self.raw(), &mut bits) };
    match HostError::of_status(status) {
      None => Ok(WindowCapabilities::of(bits)),
      Some(error) => Err(JsError::from(error)),
    }
  }

  /// Makes a window.
  pub fn create_window(&self, options: WindowOptions) -> Call<WindowId> {
    create_window(options)
  }

  /// The window `id`, as the plugin names it.
  pub fn window(&self, id: WindowId) -> Window {
    window(id)
  }

  /// Runs `f` on the UI thread, and answers its result here once it ran.
  pub fn run_on_ui<F, R>(&self, f: F) -> RunOnUi<F, R>
  where
    F: FnOnce() -> R + Send + 'static,
    R: Send + 'static,
  {
    run_on_ui(f)
  }

  fn subscribe<F>(&self, id: WindowId, kind_mask: u32, cb: F) -> Result<Subscription, JsError>
  where
    F: FnMut(&WindowEvent) + 'static,
  {
    let Some(host) = host_table() else {
      return Err(JsError::from(HostError::state()));
    };
    let on = window_entry(host, END_WINDOW_ON, |host| host.window_on).map_err(JsError::from)?;
    let caller = caller_raw(self.raw())?;
    let raw_caller = caller.to_sys();
    let data = Box::into_raw(Box::new(cb));
    let mut subscription: u64 = 0;
    // SAFETY: the env is the one of the call, the caller lives for it, and the
    // callback block goes to the host, which drops it once.
    let status = unsafe {
      on(
        self.raw(),
        &raw_caller,
        id,
        kind_mask,
        Some(event_cb::<F>),
        data.cast::<c_void>(),
        Some(event_drop::<F>),
        ptr::null(),
        &mut subscription,
        ptr::null_mut(),
      )
    };
    if let Some(error) = HostError::of_status(status) {
      // The host did not take the callback block: it is the one of the plugin
      // still.
      // SAFETY: the block came from `Box::into_raw` just above.
      drop(unsafe { Box::from_raw(data) });
      return Err(JsError::from(error));
    }
    Ok(Subscription(subscription))
  }

  fn unsubscribe(&self, subscription: Subscription) {
    if subscription.0 == 0 {
      return;
    }
    let Some(host) = host_table() else {
      return;
    };
    let Ok(off) = window_entry(host, END_WINDOW_OFF, |host| host.window_off) else {
      return;
    };
    let caller = match caller_raw(self.raw()) {
      Ok(caller) => caller,
      Err(_) => return,
    };
    let raw_caller = caller.to_sys();
    // SAFETY: the env is the one of the call, and the caller lives for it.
    unsafe { off(self.raw(), &raw_caller, subscription.0) };
  }
}

/// Runs `f` with the env of the call under way, where there is one.
fn with_env<R>(f: impl FnOnce(Env<'static>) -> R) -> Option<R> {
  let raw = call_env()?;
  let host = host_table()?;
  // SAFETY: the env of the call under way, and the table of its host, live as
  // long as the call.
  Some(f(unsafe { Env::from_raw(raw, host) }))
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
  let host = host_table().ok_or_else(HostError::state)?;
  let get = window_entry(host, END_CALLER_GET, |host| host.caller_get)?;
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
  match HostError::of_status(status) {
    None
      if raw.kind == sys::CALLER_HOST
        || raw.kind == sys::CALLER_PAGE
        || raw.kind == sys::CALLER_WORKER =>
    {
      Ok(Caller::of(&raw))
    }
    None => Err(HostError::abi()),
    Some(error) => Err(error),
  }
}

/// The two calls of a token, where the host of this table has them.
fn take_call() -> Option<(*mut sys::Env, sys::CallTake)> {
  let env = call_env()?;
  let host = host_table()?;
  let take = window_entry(host, END_CALL_TAKE, |host| host.call_take).ok()?;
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
      self.kind, self.origin, self.window_id, self.context
    )
  }
}

/// The bits of the shape of a window.
pub use web0_plugin_sys::{
  SHAPE_ACCEPT_EVENTS, SHAPE_DECORATED, SHAPE_FOCUSABLE, SHAPE_FORWARD_MOUSE, SHAPE_FRAMELESS,
  SHAPE_FULLSCREEN, SHAPE_ON_TOP, SHAPE_RESIZABLE, SHAPE_TRANSPARENT,
};
