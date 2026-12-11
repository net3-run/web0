//! The C interface of the engine: what the client calls, and all the unsafe
//! there is in this crate. The pointers are the caller's to keep right, and
//! a wrong one is the caller's crash: the engine trusts nothing else about
//! them than what the header says.

#![allow(unsafe_code)]

use std::{
  ffi::{c_char, c_str::CStr},
  ptr::null_mut,
  slice::{from_raw_parts, from_raw_parts_mut},
  str::from_utf8,
};

use crate::{Ask, Error, Policy, Rule, Site, Why};

/// A span of UTF-8 text: where it starts and how many bytes it holds.
#[derive(Clone, Copy)]
#[repr(C)]
pub struct TextIn {
  at: *const c_char,
  len: usize,
}

/// One rule as the config has it: an origin pattern, and the names it allows
/// in a list of C strings that ends with null.
#[repr(C)]
pub struct RuleIn {
  origin: *const c_char,
  allow_li: *const *const c_char,
}

/// Where a request comes from. The port is 0 where the origin has none; the
/// default port of the scheme is one it leaves out, and makes no difference.
#[repr(C)]
pub struct SiteIn {
  scheme: TextIn,
  host: TextIn,
  port: u16,
  opaque: bool,
  fenced: bool,
}

/// The policy of the process, for the client to hold.
#[repr(C)]
pub struct Handle {
  policy: Policy,
}

/// The text of a span. None where bytes are named and the pointer is null,
/// or where the bytes are not UTF-8.
///
/// # Safety
///
/// Where `text` has a length, its pointer is that many bytes to read.
unsafe fn text_of<'a>(text: TextIn) -> Option<&'a str> {
  if text.len == 0 {
    return Some("");
  }
  if text.at.is_null() {
    return None;
  }
  from_utf8(unsafe { from_raw_parts(text.at.cast::<u8>(), text.len) }).ok()
}

/// The C strings at `list`, a list that ends with null. The place of the
/// first one that is not UTF-8 is what comes back where there is one.
///
/// # Safety
///
/// `list` is null, or a list of C strings that ends with null, all alive as
/// long as `'a`.
unsafe fn c_str_li_of<'a>(list: *const *const c_char) -> Result<Vec<&'a str>, usize> {
  let mut name_li = Vec::new();
  if list.is_null() {
    return Ok(name_li);
  }
  for at in 0.. {
    let text = unsafe { list.add(at).read() };
    if text.is_null() {
      break;
    }
    let Ok(text) = unsafe { CStr::from_ptr(text) }.to_str() else {
      return Err(at);
    };
    name_li.push(text);
  }
  Ok(name_li)
}

/// Puts `text` in `error` as a C string, cut to what `error_len` bytes hold
/// and never inside a character. Nothing where there is no room for one.
///
/// # Safety
///
/// `error` is null, or `error_len` bytes to write.
unsafe fn put_error(error: *mut c_char, error_len: usize, text: &str) {
  if error.is_null() || error_len < 2 {
    return;
  }
  let mut end = text.len().min(error_len - 1);
  while !text.is_char_boundary(end) {
    end -= 1;
  }
  let dest = unsafe { from_raw_parts_mut(error.cast::<u8>(), error_len) };
  dest[..end].copy_from_slice(&text.as_bytes()[..end]);
  dest[end] = 0;
}

/// Compiles `rule_count` rules. The result is for `web0_policy_free`. Where a
/// rule is wrong the result is null and `error` says which.
///
/// # Safety
///
/// `rule_li` holds `rule_count` rules whose strings live for the call.
/// `error` is null, or `error_len` bytes to write.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_policy_new(
  rule_li: *const RuleIn,
  rule_count: usize,
  error: *mut c_char,
  error_len: usize,
) -> *mut Handle {
  // A count with no list is a caller bug, not an empty policy: an empty
  // policy denies everything, which would hide the bug.
  if rule_count != 0 && rule_li.is_null() {
    unsafe { put_error(error, error_len, "the rules are missing") };
    return null_mut();
  }
  let rule_in_li: &[RuleIn] = if rule_count == 0 {
    &[]
  } else {
    unsafe { from_raw_parts(rule_li, rule_count) }
  };
  // The rules borrow the lists of their names, so the lists are made first,
  // all at once: nothing moves them after.
  struct Read<'a> {
    origin: &'a str,
    allow_li: Vec<&'a str>,
  }
  let mut read_li: Vec<Read> = Vec::with_capacity(rule_in_li.len());
  for (at, rule_in) in rule_in_li.iter().enumerate() {
    // A rule is wrong where its origin is missing or is not UTF-8, as where
    // it is not a pattern. So is a name of its allow list that is not UTF-8:
    // one left out would be a rule saying less than the config wrote.
    let origin = if rule_in.origin.is_null() {
      Err("the origin is missing")
    } else {
      unsafe { CStr::from_ptr(rule_in.origin) }
        .to_str()
        .map_err(|_| "its bytes are not UTF-8")
    };
    let why = match (origin, unsafe { c_str_li_of(rule_in.allow_li) }) {
      (Ok(origin), Ok(allow_li)) => {
        read_li.push(Read { origin, allow_li });
        continue;
      }
      (Err(reason), _) => Why::origin("", reason),
      (_, Err(_)) => Why::Bytes,
    };
    let why = Error { rule: at + 1, why };
    unsafe { put_error(error, error_len, &why.to_string()) };
    return null_mut();
  }
  let taken_li = read_li
    .iter()
    .map(|read| Rule {
      origin: read.origin,
      allow_li: read.allow_li.as_slice(),
    })
    .collect::<Vec<_>>();
  match Policy::new(&taken_li) {
    Ok(policy) => Box::into_raw(Box::new(Handle { policy })),
    Err(why) => {
      unsafe { put_error(error, error_len, &why.to_string()) };
      null_mut()
    }
  }
}

/// Lets a policy go. Null is allowed.
///
/// # Safety
///
/// `policy` is null, or what `web0_policy_new` gave back, let go of once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_policy_free(policy: *mut Handle) {
  if !policy.is_null() {
    drop(unsafe { Box::from_raw(policy) });
  }
}

/// Whether a rule of the policy is about the page at `site`: the page may
/// enter an application window. False where anything is missing or wrong.
///
/// # Safety
///
/// `policy` and `site` are null, or what the caller keeps alive for the call,
/// with the bytes their spans name.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_policy_trusted(policy: *const Handle, site: *const SiteIn) -> bool {
  if policy.is_null() || site.is_null() {
    return false;
  }
  let site_in = unsafe { &*site };
  let (Some(scheme), Some(host)) = (unsafe { text_of(site_in.scheme) }, unsafe {
    text_of(site_in.host)
  }) else {
    return false;
  };
  let site = Site {
    scheme,
    host,
    port: (site_in.port != 0).then_some(site_in.port),
    opaque: site_in.opaque,
    fenced: site_in.fenced,
  };
  unsafe { &*policy }.policy.trusted(site)
}

/// Whether the policy lets the page at `site` have what `name` names, as the
/// config writes it: a permission, or `plugin:<module>`. False where anything
/// is missing or wrong.
///
/// # Safety
///
/// `policy` and `site` are null, or what the caller keeps alive for the call,
/// with the bytes their spans name.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_policy_allows(
  policy: *const Handle,
  site: *const SiteIn,
  name: TextIn,
) -> bool {
  if policy.is_null() || site.is_null() {
    return false;
  }
  let site_in = unsafe { &*site };
  let (Some(scheme), Some(host), Some(name)) = (
    unsafe { text_of(site_in.scheme) },
    unsafe { text_of(site_in.host) },
    unsafe { text_of(name) },
  ) else {
    return false;
  };
  let site = Site {
    scheme,
    host,
    port: (site_in.port != 0).then_some(site_in.port),
    opaque: site_in.opaque,
    fenced: site_in.fenced,
  };
  unsafe { &*policy }.policy.allows(site, Ask::new(name))
}
