use core::{mem::size_of, ptr};
use std::string::String;

use web0_plugin_sys as sys;

use super::{WindowId, ui::wake};
use crate::{
  env::{call_env, host_table},
  error::HostError,
};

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
  pub(super) const fn of(raw: &sys::WindowState) -> Self {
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
pub(super) enum Op {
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
  pub(super) fn start(&self, ctx: u64) -> Result<sys::CallToken, HostError> {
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
