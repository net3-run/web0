//! __NAME__: a plugin of web0.
//!
//! The module a page imports as `web0:__NAME__`, the bytes of the page read
//! in place, and a resource the page holds. The host of the tests drives the
//! entries of the ABI without a browser: add `web0_plugin_test_host` as a
//! dev-dependency, and a file of `tests/` registers the plugin the way the
//! host of the client does, one call of `web0_plugin_main` and one of the
//! registration it hands over. The reference is `crate/builtin/tray`.

use core::ffi::{CStr, c_char};

use web0_plugin::{plugin, raw::FnDesc};

/// The descriptor of the function `name` of the plugin, as the page imports
/// it. No part of the page module: the fake host of a test drives the
/// entries of the ABI through it, as `tests/host.rs` does. `None` for a
/// name the plugin does not export.
#[doc(hidden)]
#[must_use]
pub fn desc_of(name: &str) -> Option<&'static FnDesc> {
  __WEB0_FN_LI
    .iter()
    .copied()
    .find(|desc| desc_name(desc.name) == name.as_bytes())
}

/// The bytes of a C name of the registration, without the end.
fn desc_name(name: *const c_char) -> &'static [u8] {
  // SAFETY: the registration carries names of this module, each a C string
  // that lives for the process.
  unsafe { CStr::from_ptr(name) }.to_bytes()
}

/// The module a page imports as `web0:__NAME__`.
#[plugin(name = "__NAME__")]
mod api {
  use web0_plugin::{JsError, KeepAliveGuard, Own, PinnedBuf, Take, export};

  /// Adds two numbers.
  #[export]
  pub fn add(a: u32, b: u32) -> u32 {
    a + b
  }

  /// A point of the plane, crossed as `{ x, y }`.
  #[derive(web0_plugin::FromJs, web0_plugin::ToJs)]
  pub struct Point {
    pub x: f64,
    pub y: f64,
  }

  /// The middle of two points.
  #[export]
  pub fn midpoint(a: Point, b: Point) -> Point {
    Point {
      x: (a.x + b.x) / 2.0,
      y: (a.y + b.y) / 2.0,
    }
  }

  /// The number of bytes of a value of the page. The host pins the store of
  /// the buffer, so the bytes stay put while the call reads them, and a
  /// copy is none. The pin may live past the call, across an `await`: the
  /// bytes answer an empty slice once the context of the page closed.
  #[export]
  pub fn len(bytes: PinnedBuf) -> u32 {
    // The buffers of a page stay far below 4 GiB: the cast never truncates.
    bytes.len() as u32
  }

  /// A session the page holds: while one is there, the app outlives its
  /// windows, as a tray icon does (2003). The guard is one demand of the
  /// context of the call; the close of the context gives back what a
  /// wrapper that never dropped left over.
  #[web0_plugin::resource]
  pub struct Session {
    /// The demand that keeps the app up while the session is there.
    keep_alive: Option<KeepAliveGuard>,
  }

  /// Starts a session: the app stays until the page ends it, the wrapper is
  /// collected, or the context of the page closed.
  #[export]
  pub fn start() -> Result<Own<Session>, JsError> {
    Ok(Own::new(Session {
      keep_alive: Some(KeepAliveGuard::add()?),
    }))
  }

  /// Ends a session: once the last one went, the app may idle out again.
  #[export]
  pub fn stop(mut session: Take<Session>) {
    drop(session.keep_alive.take());
  }
}
