//! The capability vocabulary of web0: a small, closed set of names.
//!
//! A name is what a caller of the host services may do: read or write its own
//! window, change its shape, create windows, reach the windows of others,
//! send messages to the startup script, keep the app alive. The startup
//! script grants them when it opens a window with `cap_li` (1602); the host
//! checks them before any native window is touched.
//!
//! The vocabulary is closed on purpose: a name that is not here is refused,
//! never quietly taken for something else. The names are the strings of the
//! JavaScript side, so they do not change.
//!
//! ```
//! use web0_cap::{Cap, CapSet};
//!
//! let set = CapSet::parse(&["win:read", "win:write"])?;
//! assert!(set.has(Cap::WinRead));
//! assert_eq!(set, CapSet::app_page());
//! assert!(CapSet::app_page().subset_of(CapSet::ALL));
//! # Ok::<(), web0_cap::UnknownName<'_>>(())
//! ```

#![deny(unsafe_code)]

use std::fmt;

mod error;
pub mod ffi;

pub use error::UnknownName;

// The bits of a set travel through an `i32` at the C interface, where -1 is
// "no such name": the vocabulary keeps a bit clear of the sign.
const _: () = assert!(Cap::ALL.len() <= 31);

/// One capability of the vocabulary.
///
/// The order is the order of the bits of a [`CapSet`]; the names are the
/// strings of the JavaScript side.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum Cap {
  /// Read the bounds, the state, the title, the zoom and the platform
  /// capabilities of the window.
  WinRead = 0,
  /// Change the bounds, the title and the visibility of the window, move it,
  /// drag it, minimize, maximize, restore, focus and close it.
  WinWrite = 1,
  /// Change the shape of the window: framed, transparent, on top, ignoring
  /// the mouse or forwarding it, in the taskbar or not.
  WinShape = 2,
  /// Create a window.
  WinCreate = 3,
  /// Reach the windows that are not the caller's own, within what those
  /// windows are granted.
  WinOthers = 4,
  /// Send messages to and receive them from the startup script.
  MsgHost = 5,
  /// Keep the app alive and end the process.
  AppLifecycle = 6,
}

impl Cap {
  /// Every capability, in the order of the bits.
  pub const ALL: [Self; 7] = [
    Self::WinRead,
    Self::WinWrite,
    Self::WinShape,
    Self::WinCreate,
    Self::WinOthers,
    Self::MsgHost,
    Self::AppLifecycle,
  ];

  /// The name of the capability, as the JavaScript side writes it.
  pub const fn name(self) -> &'static str {
    match self {
      Self::WinRead => "win:read",
      Self::WinWrite => "win:write",
      Self::WinShape => "win:shape",
      Self::WinCreate => "win:create",
      Self::WinOthers => "win:others",
      Self::MsgHost => "msg:host",
      Self::AppLifecycle => "app:lifecycle",
    }
  }

  /// The bit of the capability in a [`CapSet`].
  pub const fn bit(self) -> u32 {
    1u32 << (self as u32)
  }

  /// The capability of `name`, or nothing where the vocabulary has no such
  /// name.
  pub fn of_name(name: &str) -> Option<Self> {
    // The vocabulary is a handful of short names: the match compares bytes
    // and allocates nothing. A name that is not here is refused.
    Some(match name {
      "win:read" => Self::WinRead,
      "win:write" => Self::WinWrite,
      "win:shape" => Self::WinShape,
      "win:create" => Self::WinCreate,
      "win:others" => Self::WinOthers,
      "msg:host" => Self::MsgHost,
      "app:lifecycle" => Self::AppLifecycle,
      _ => return None,
    })
  }
}

/// A set of capabilities.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct CapSet(u32);

impl CapSet {
  /// No capability at all.
  pub const NONE: Self = Self(0);
  /// Every capability the vocabulary has.
  pub const ALL: Self = Self((1u32 << Cap::ALL.len()) - 1);

  /// The set of one capability.
  pub const fn of(cap: Cap) -> Self {
    Self(cap.bit())
  }

  /// What an application page gets without a grant: reading and writing its
  /// own window, so moving, minimizing and renaming it need no setup.
  pub const fn app_page() -> Self {
    Self(Self::of(Cap::WinRead).0 | Self::of(Cap::WinWrite).0)
  }

  /// The set that holds every capability named in `name_li`. The first name
  /// that is not in the vocabulary is the error: a mistyped grant is never
  /// taken for a smaller one.
  pub fn parse<'a>(name_li: &[&'a str]) -> Result<Self, UnknownName<'a>> {
    let mut set = Self::NONE;
    for &name in name_li {
      match Cap::of_name(name) {
        Some(cap) => set = set.with(cap),
        None => return Err(UnknownName(name)),
      }
    }
    Ok(set)
  }

  /// Whether the set holds `cap`.
  pub const fn has(self, cap: Cap) -> bool {
    self.0 & cap.bit() != 0
  }

  /// The set and `cap`.
  pub const fn with(self, cap: Cap) -> Self {
    Self(self.0 | cap.bit())
  }

  /// The set without `cap`.
  pub const fn without(self, cap: Cap) -> Self {
    Self(self.0 & !cap.bit())
  }

  /// The two sets together.
  pub const fn union(self, other: Self) -> Self {
    Self(self.0 | other.0)
  }

  /// The bits of the set.
  pub const fn bits(self) -> u32 {
    self.0
  }

  /// The set the bits name. Bits the vocabulary does not have are left out.
  pub const fn from_bits(bits: u32) -> Self {
    Self(bits & Self::ALL.0)
  }

  /// Whether the set is empty.
  pub const fn is_empty(self) -> bool {
    self.0 == 0
  }

  /// Whether every capability of the set is in `other`: the grant of a
  /// caller covers what it hands to a window it creates.
  pub const fn subset_of(self, other: Self) -> bool {
    self.0 & !other.0 == 0
  }

  /// What `need` asks for and the set does not have.
  pub const fn missing(self, need: Self) -> Self {
    Self(need.0 & !self.0)
  }

  /// The capabilities of the set, in the order of the bits.
  pub fn cap_li(self) -> impl Iterator<Item = Cap> {
    Cap::ALL.into_iter().filter(move |cap| self.has(*cap))
  }

  /// The names of the set, in the order of the bits.
  pub fn name_li(self) -> impl Iterator<Item = &'static str> {
    self.cap_li().map(Cap::name)
  }
}

impl fmt::Display for CapSet {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    // One pass over the bits, with the separator between them.
    let mut first = true;
    for name in self.name_li() {
      if !first {
        f.write_str(" ")?;
      }
      first = false;
      f.write_str(name)?;
    }
    Ok(())
  }
}
