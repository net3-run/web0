//! The C interface of the engine: what the client calls, and all the unsafe
//! there is in this crate. The pointers are the caller's to keep right, and a
//! wrong one is the caller's crash: the engine trusts nothing else about them
//! than what the header says.

#![allow(unsafe_code)]

use std::{
  ffi::c_char,
  ptr::{null, null_mut, slice_from_raw_parts_mut},
  slice,
  str::from_utf8,
};

use crate::{Answer, Site, error::Error};

/// The kind of an answer that holds a file.
const FILE: i32 = 0;
/// The kind of an answer that asks for the slash that ends a directory.
const DIR: i32 = 1;
/// The kind of an answer that has nothing to give.
const MISSING: i32 = 2;

/// A span of text: where it starts and how many bytes it holds.
#[derive(Clone, Copy)]
#[repr(C)]
pub struct Text {
  pub at: *const c_char,
  pub len: usize,
}

/// The site of the process, for the client to hold.
#[repr(C)]
pub struct Handle {
  site: Site,
}

/// What a path of the site came to. The kinds are the ones of the header.
#[repr(C)]
pub struct AnswerOut {
  kind: i32,
  mime: Text,
  charset: Text,
  /// The bytes of a file: the caller lets them go with `web0_site_answer_free`.
  at: *mut u8,
  len: usize,
  why: Text,
  denied: i32,
}

impl Text {
  /// The span of a text the crate keeps for the life of the process.
  fn kept(text: &'static str) -> Self {
    Self {
      at: text.as_ptr().cast(),
      len: text.len(),
    }
  }

  /// A span of nothing.
  fn none() -> Self {
    Self { at: null(), len: 0 }
  }
}

impl AnswerOut {
  fn of(answer: Answer) -> Self {
    match answer {
      Answer::File {
        mime,
        charset,
        bytes,
      } => {
        let bytes: Box<[u8]> = bytes.into_boxed_slice();
        let len = bytes.len();
        Self {
          kind: FILE,
          mime: Text::kept(mime),
          charset: charset.map_or_else(Text::none, Text::kept),
          at: Box::into_raw(bytes) as *mut u8,
          len,
          why: Text::none(),
          denied: 0,
        }
      }
      Answer::Dir => Self {
        kind: DIR,
        mime: Text::none(),
        charset: Text::none(),
        at: null_mut(),
        len: 0,
        why: Text::none(),
        denied: 0,
      },
      Answer::Missing { why, denied } => Self {
        kind: MISSING,
        mime: Text::none(),
        charset: Text::none(),
        at: null_mut(),
        len: 0,
        why: Text::kept(why),
        denied: i32::from(denied),
      },
    }
  }
}

/// The text of a span. None where bytes are named and the pointer is null, or
/// where the bytes are not UTF-8.
///
/// # Safety
///
/// Where `text` has a length, its pointer is that many bytes to read.
unsafe fn text_of<'a>(text: Text) -> Option<&'a str> {
  if text.len == 0 {
    return Some("");
  }
  if text.at.is_null() {
    return None;
  }
  from_utf8(unsafe { slice::from_raw_parts(text.at.cast::<u8>(), text.len) }).ok()
}

/// Opens the site of `root`. Null where the directory is not one, and `error`
/// says why: a text the crate keeps, for the caller to copy.
///
/// # Safety
///
/// `root` names its bytes; `error` is null, or one span to write.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_site_new(root: Text, error: *mut Text) -> *mut Handle {
  let site = unsafe { text_of(root) }
    .ok_or(Error::Text)
    .and_then(Site::new);
  match site {
    Ok(site) => Box::into_raw(Box::new(Handle { site })),
    Err(why) => {
      if let Some(error) = unsafe { error.as_mut() } {
        *error = Text::kept(why.text());
      }
      null_mut()
    }
  }
}

/// Closes a site. Null is allowed.
///
/// # Safety
///
/// `handle` is null, or what `web0_site_new` gave back, let go of once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_site_free(handle: *mut Handle) {
  if !handle.is_null() {
    drop(unsafe { Box::from_raw(handle) });
  }
}

/// What the path of a URL of the site comes to. The answer is the caller's:
/// its bytes are let go of with `web0_site_answer_free`.
///
/// # Safety
///
/// `handle` and `path` are null, or what the caller keeps alive for the call,
/// with the bytes their spans name.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_site_read(handle: *const Handle, path: Text) -> AnswerOut {
  let Some(handle) = (unsafe { handle.as_ref() }) else {
    return AnswerOut::of(Answer::Missing {
      why: "the site is not open",
      denied: true,
    });
  };
  let Some(path) = (unsafe { text_of(path) }) else {
    return AnswerOut::of(Answer::Missing {
      why: "its name is not UTF-8",
      denied: true,
    });
  };
  AnswerOut::of(handle.site.read(path))
}

/// Lets the bytes of an answer go, where it has any. Null is allowed, and so
/// is an answer of nothing: the call is the same for every kind.
///
/// # Safety
///
/// `answer` is null, or what `web0_site_read` gave back, its bytes let go of
/// once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_site_answer_free(answer: *mut AnswerOut) {
  let Some(answer) = (unsafe { answer.as_mut() }) else {
    return;
  };
  unsafe { web0_site_bytes_free(answer.at, answer.len) };
  answer.at = null_mut();
}

/// Lets bytes of the engine go: what an answer points at, for the caller that
/// took them over. Null is allowed.
///
/// # Safety
///
/// `at` is null, or what `web0_site_read` gave back as the bytes of a file,
/// with `len` the length it gave, let go of once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_site_bytes_free(at: *mut u8, len: usize) {
  if at.is_null() {
    return;
  }
  drop(unsafe { Box::from_raw(slice_from_raw_parts_mut(at, len)) });
}
