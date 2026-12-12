//! The C interface of the vocabulary: what the client calls, and all the
//! unsafe there is in this crate. A pointer that does not name what the
//! header says is the caller's crash: nothing else is trusted about it.

#![allow(unsafe_code)]

use std::{ffi::c_char, ptr, slice::from_raw_parts, str::from_utf8};

use crate::{Cap, CapSet};

/// A span of UTF-8 text: where it starts and how many bytes it holds.
#[derive(Clone, Copy)]
#[repr(C)]
pub struct Text {
  pub at: *const c_char,
  pub len: usize,
}

impl Text {
  /// The name of `cap` as a span of the text of the crate, which lives as
  /// long as the process.
  fn of_cap(cap: Cap) -> Self {
    let name = cap.name();
    Self {
      at: name.as_ptr().cast::<c_char>(),
      len: name.len(),
    }
  }

  /// A span that names nothing.
  const NONE: Self = Self {
    at: ptr::null(),
    len: 0,
  };
}

/// Every capability the vocabulary has, as the bits of a set.
#[unsafe(no_mangle)]
pub extern "C" fn web0_cap_all() -> u32 {
  CapSet::ALL.bits()
}

/// What an application page gets without a grant: `win:read` and
/// `win:write`.
#[unsafe(no_mangle)]
pub extern "C" fn web0_cap_app_page() -> u32 {
  CapSet::app_page().bits()
}

/// The bit of the capability `text` names, or -1 where the vocabulary has no
/// such name, including where the bytes are not UTF-8.
///
/// # Safety
///
/// Where `text` has a length, its pointer is that many bytes to read.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_cap_of_name(text: Text) -> i32 {
  let name = if text.len == 0 {
    ""
  } else if text.at.is_null() {
    return -1;
  } else {
    let bytes = unsafe { from_raw_parts(text.at.cast::<u8>(), text.len) };
    match from_utf8(bytes) {
      Ok(name) => name,
      Err(_) => return -1,
    }
  };
  match Cap::of_name(name) {
    Some(cap) => cap.bit() as i32,
    None => -1,
  }
}

/// The name of the capability whose bit is `bit`, or a span that names
/// nothing where `bit` is not one capability of the vocabulary.
#[unsafe(no_mangle)]
pub extern "C" fn web0_cap_name(bit: u32) -> Text {
  Cap::ALL
    .into_iter()
    .find(|cap| cap.bit() == bit)
    .map_or(Text::NONE, Text::of_cap)
}

/// Whether every capability of `sub` is one of `super_set`: a caller hands a
/// window it creates no more than it holds.
#[unsafe(no_mangle)]
pub extern "C" fn web0_cap_subset(sub: u32, super_set: u32) -> bool {
  CapSet(sub).subset_of(CapSet(super_set))
}
