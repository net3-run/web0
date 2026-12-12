//! The bytes a slot of a return value borrows: a `String` the entry answers
//! with lives in the plugin only until the entry returns, and the host reads
//! the slot after that. The arena keeps those bytes, and the next call on the
//! thread reuses them.
//!
//! A call may be nested in another one, a getter or a proxy trap running a JS
//! function that calls the plugin again. The nested call never frees the bytes
//! of the call around it: only the outermost frame resets the slab, once the
//! host has read what the call answered.

use core::ptr;
use std::cell::{Cell, RefCell};

/// The bytes of a chunk of the slab. A bigger allocation gets a chunk of its
/// own length, so the pointer of every allocation stays put.
const CHUNK: usize = 64 * 1024;

/// The chunks the slab keeps between calls: a hot thread reuses them, and a
/// call that needed more gives the extra ones back.
const CHUNK_MAX: usize = 8;

thread_local! {
  // The bytes the calls of this thread retained.
  static SLAB: RefCell<Slab> = const { RefCell::new(Slab::new()) };
  // How many calls are on the stack of this thread.
  static DEPTH: Cell<u32> = const { Cell::new(0) };
}

/// A bump slab of chunks: an allocation is a slice of the chunk in use, a
/// chunk never moves, and the next call reuses the chunks of the one before
/// from the first one.
struct Slab {
  chunk_li: Vec<Box<[u8]>>,
  // The chunk in use, its length, and the bytes of it in use.
  top: usize,
  at: usize,
  used: usize,
}

impl Slab {
  const fn new() -> Self {
    Self {
      chunk_li: Vec::new(),
      top: 0,
      at: 0,
      used: 0,
    }
  }

  /// The bytes of a new allocation of `len` bytes: the bytes left in the chunk
  /// in use, the next chunk of the call before, or a new chunk of at least
  /// [`CHUNK`] bytes.
  fn alloc(&mut self, len: usize) -> *mut u8 {
    if len == 0 {
      return ptr::NonNull::<u8>::dangling().as_ptr();
    }
    while self.used + len > self.at {
      if self.top + 1 < self.chunk_li.len() {
        self.top += 1;
        self.at = self.chunk_li[self.top].len();
        self.used = 0;
      } else {
        let chunk = vec![0u8; len.max(CHUNK)].into_boxed_slice();
        self.at = chunk.len();
        self.used = 0;
        self.chunk_li.push(chunk);
        self.top = self.chunk_li.len() - 1;
      }
    }
    // SAFETY: the chunk in use holds the bytes from `used` on, and the loop
    // above made room for `len` of them.
    let data = unsafe {
      self
        .chunk_li
        .get_unchecked_mut(self.top)
        .as_mut_ptr()
        .add(self.used)
    };
    self.used += len;
    data
  }

  /// Lets the bytes of the call go and keeps the chunks for the next one.
  fn reset(&mut self) {
    if self.chunk_li.len() > CHUNK_MAX {
      self.chunk_li.truncate(CHUNK_MAX);
    }
    self.top = 0;
    self.at = self.chunk_li.first().map_or(0, |chunk| chunk.len());
    self.used = 0;
  }
}

/// One call on the stack of the thread. Dropping it takes the depth back, and
/// the outermost one frees the bytes of the call for the next one.
pub(crate) struct Frame;

impl Drop for Frame {
  fn drop(&mut self) {
    DEPTH.with(|depth| {
      let left = depth.get().saturating_sub(1);
      depth.set(left);
      if left == 0 {
        // The host has read the slot of the call: the bytes are free to reuse.
        SLAB.with(|slab| slab.borrow_mut().reset());
      }
    });
  }
}

/// Enters a call: a nested one leaves the bytes of the call around it.
pub(crate) fn enter() -> Frame {
  DEPTH.with(|depth| depth.set(depth.get() + 1));
  Frame
}

/// Keeps `text` until the next outermost call of this thread and answers its
/// bytes.
pub(crate) fn retain(text: &str) -> (*const u8, usize) {
  retain_bytes(text.as_bytes())
}

/// Keeps the Latin-1 bytes of a fast call as UTF-8 until the next outermost
/// call of this thread, and answers them: every byte of 0x80..=0xFF is one
/// code point of two bytes, and the bytes below are ASCII as they stand.
pub(crate) fn retain_latin1(bytes: &[u8]) -> (*const u8, usize) {
  let len = bytes
    .iter()
    .map(|byte| if byte.is_ascii() { 1 } else { 2 })
    .sum();
  let data = SLAB.with(|slab| slab.borrow_mut().alloc(len));
  // SAFETY: the slab gave `len` bytes, and the loop writes exactly that many:
  // a byte of 0x80..=0xFF takes the two bytes of its UTF-8 form.
  let mut out = data;
  for &byte in bytes {
    if byte.is_ascii() {
      unsafe {
        *out = byte;
        out = out.add(1);
      }
    } else {
      unsafe {
        // The two byte form of UTF-8 of U+0080..=U+00FF.
        *out = 0xc0 | (byte >> 6);
        *out.add(1) = 0x80 | (byte & 0x3f);
        out = out.add(2);
      }
    }
  }
  (data, len)
}

/// Keeps `bytes` until the next outermost call of this thread.
fn retain_bytes(bytes: &[u8]) -> (*const u8, usize) {
  let len = bytes.len();
  let data = SLAB.with(|slab| slab.borrow_mut().alloc(len));
  // SAFETY: the slab gave `len` bytes of its own, and the source is a slice of
  // `len` bytes.
  unsafe { ptr::copy_nonoverlapping(bytes.as_ptr(), data, len) };
  (data, len)
}

#[cfg(test)]
mod test {
  use core::slice::from_raw_parts;

  use super::*;

  fn bytes_of(data: *const u8, len: usize) -> Vec<u8> {
    // SAFETY: the arena keeps the bytes of the call.
    unsafe { from_raw_parts(data, len) }.to_vec()
  }

  fn chunk_count() -> usize {
    SLAB.with(|slab| slab.borrow().chunk_li.len())
  }

  #[test]
  fn the_bytes_of_a_call_survive_a_nested_one() {
    let outer = enter();
    let (first, len) = retain("outer");
    {
      let _nested = enter();
      let (second, second_len) = retain("inner");
      assert_ne!(first, second);
      assert_eq!(bytes_of(second, second_len), b"inner");
    }
    assert_eq!(bytes_of(first, len), b"outer");
    drop(outer);
    // The host reads the slot after the outermost frame goes.
    assert_eq!(bytes_of(first, len), b"outer");
  }

  #[test]
  fn the_slab_reuses_the_chunks_of_the_call_before() {
    let outer = enter();
    let mut at_li = Vec::new();
    for _ in 0..8 {
      at_li.push(retain("x").0);
    }
    let chunk_li = chunk_count();
    drop(outer);
    let next = enter();
    let (again, len) = retain("x");
    assert_eq!(again, at_li[0]);
    assert_eq!(bytes_of(again, len), b"x");
    drop(next);
    assert_eq!(chunk_count(), chunk_li);
  }

  #[test]
  fn a_large_allocation_keeps_the_pointers_of_the_chunks_before() {
    let outer = enter();
    let (first, first_len) = retain("first");
    let big = vec![0x5a; CHUNK + 1];
    let (big_data, big_len) = retain_bytes(&big);
    let (last, last_len) = retain("last");
    // The chunk before the large one never moved, and the large one is whole.
    assert_eq!(bytes_of(first, first_len), b"first");
    assert_eq!(bytes_of(big_data, big_len), big);
    assert_eq!(bytes_of(last, last_len), b"last");
    drop(outer);
  }

  #[test]
  fn the_extra_chunks_of_a_call_go_with_its_outermost_frame() {
    let outer = enter();
    let big = vec![0u8; CHUNK + 1];
    for _ in 0..CHUNK_MAX + 2 {
      let (data, len) = retain_bytes(&big);
      assert_eq!(bytes_of(data, len), big);
    }
    assert!(chunk_count() > CHUNK_MAX);
    drop(outer);
    assert_eq!(chunk_count(), CHUNK_MAX);
  }

  #[test]
  fn the_latin1_text_is_the_utf8_of_the_bytes() {
    let _frame = enter();
    let (data, len) = retain_latin1(&[b'a', 0xe9, 0xff]);
    // SAFETY: the transcode wrote `len` bytes of UTF-8.
    let text = unsafe { from_raw_parts(data, len) };
    assert_eq!(text, "a\u{e9}\u{ff}".as_bytes());
    assert_eq!(retain("").1, 0);
  }
}
