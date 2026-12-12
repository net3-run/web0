//! The bytes a slot of a return value borrows: a `String` the entry answers
//! with lives in the plugin only until the entry returns, and the host reads
//! the slot after that. The arena keeps those bytes until the start of the
//! next outermost call on the thread.
//!
//! A call may be nested in another one, a getter or a proxy trap running a JS
//! function that calls the plugin again. The nested call never frees the bytes
//! of the call around it: only the start of an outermost call clears the
//! arena, once the host has read what the previous one answered.

use std::cell::{Cell, RefCell};

thread_local! {
  // The bytes of the strings of the calls under way.
  static RETAIN: RefCell<Vec<Box<[u8]>>> = const { RefCell::new(Vec::new()) };
  // How many calls are on the stack of this thread.
  static DEPTH: Cell<u32> = const { Cell::new(0) };
}

/// One call on the stack of the thread. Dropping it takes the depth back.
pub(crate) struct Frame;

impl Drop for Frame {
  fn drop(&mut self) {
    DEPTH.with(|depth| depth.set(depth.get().saturating_sub(1)));
  }
}

/// Enters a call: the outermost one lets the bytes of the previous call go,
/// a nested one leaves them.
pub(crate) fn enter() -> Frame {
  DEPTH.with(|depth| {
    if depth.get() == 0 {
      RETAIN.with(|retain| retain.borrow_mut().clear());
    }
    depth.set(depth.get() + 1);
  });
  Frame
}

/// Keeps `text` until the next outermost call of this thread and answers its
/// bytes.
pub(crate) fn retain(text: &str) -> (*const u8, usize) {
  retain_bytes(text.as_bytes().into())
}

/// Keeps the Latin-1 bytes of a fast call as UTF-8 until the next outermost
/// call of this thread, and answers them: every byte of 0x80..=0xFF is one
/// code point of two bytes, and the bytes below are ASCII as they stand.
pub(crate) fn retain_latin1(bytes: &[u8]) -> (*const u8, usize) {
  let len = bytes
    .iter()
    .map(|byte| if byte.is_ascii() { 1 } else { 2 })
    .sum();
  let mut out = Vec::with_capacity(len);
  for &byte in bytes {
    if byte.is_ascii() {
      out.push(byte);
    } else {
      // The two byte form of UTF-8 of U+0080..=U+00FF.
      out.push(0xc0 | (byte >> 6));
      out.push(0x80 | (byte & 0x3f));
    }
  }
  retain_bytes(out.into())
}

/// Keeps `bytes` until the next outermost call of this thread.
fn retain_bytes(bytes: Box<[u8]>) -> (*const u8, usize) {
  let data = bytes.as_ptr();
  let len = bytes.len();
  RETAIN.with(|retain| retain.borrow_mut().push(bytes));
  (data, len)
}
