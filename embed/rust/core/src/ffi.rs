//! The C interface of the core: what the client calls, and all the unsafe
//! there is in this crate. The pointers are the caller's to keep right, and a
//! wrong one is the caller's crash: the engine trusts nothing else about them
//! than what the headers say.

#[cfg(unix)]
use std::os::fd::{FromRawFd, IntoRawFd};
#[cfg(windows)]
use std::os::windows::io::{FromRawHandle, IntoRawHandle};
use std::{
  ffi::{c_char, c_str::CStr},
  fs::File,
  ptr::{null, null_mut, slice_from_raw_parts_mut},
  slice::{from_raw_parts, from_raw_parts_mut},
  str::from_utf8,
};

use crate::{
  Answer, Ask, Cap, CapSet, Origin, Policy, PolicyError, Range, Rule, Site, SiteError, Why,
};

/// A span of UTF-8 text: where it starts and how many bytes it holds.
#[derive(Clone, Copy)]
#[repr(C)]
pub struct Text {
  pub at: *const c_char,
  pub len: usize,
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
  const NONE: Self = Self { at: null(), len: 0 };
}

/// The text of a span. None where bytes are named and the pointer is null,
/// or where the bytes are not UTF-8.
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
  from_utf8(unsafe { from_raw_parts(text.at.cast::<u8>(), text.len) }).ok()
}

// The capability vocabulary.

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

// The policy engine.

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
  scheme: Text,
  host: Text,
  port: u16,
  opaque: bool,
  fenced: bool,
}

/// The policy of the process, for the client to hold.
#[repr(C)]
pub struct PolicyHandle {
  policy: Policy,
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
) -> *mut PolicyHandle {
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
      Err(Why::NoOrigin)
    } else {
      unsafe { CStr::from_ptr(rule_in.origin) }
        .to_str()
        .map_err(|_| Why::OriginBytes)
    };
    let why = match (origin, unsafe { c_str_li_of(rule_in.allow_li) }) {
      (Ok(origin), Ok(allow_li)) => {
        read_li.push(Read { origin, allow_li });
        continue;
      }
      (Err(why), _) => why,
      (_, Err(_)) => Why::Bytes,
    };
    let why = PolicyError { rule: at + 1, why };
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
    Ok(policy) => Box::into_raw(Box::new(PolicyHandle { policy })),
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
pub unsafe extern "C" fn web0_policy_free(policy: *mut PolicyHandle) {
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
pub unsafe extern "C" fn web0_policy_trusted(
  policy: *const PolicyHandle,
  site: *const SiteIn,
) -> bool {
  if policy.is_null() || site.is_null() {
    return false;
  }
  let site_in = unsafe { &*site };
  let (Some(scheme), Some(host)) = (unsafe { text_of(site_in.scheme) }, unsafe {
    text_of(site_in.host)
  }) else {
    return false;
  };
  let origin = Origin {
    scheme,
    host,
    port: (site_in.port != 0).then_some(site_in.port),
    opaque: site_in.opaque,
    fenced: site_in.fenced,
  };
  unsafe { &*policy }.policy.trusted(origin)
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
  policy: *const PolicyHandle,
  site: *const SiteIn,
  name: Text,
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
  let origin = Origin {
    scheme,
    host,
    port: (site_in.port != 0).then_some(site_in.port),
    opaque: site_in.opaque,
    fenced: site_in.fenced,
  };
  unsafe { &*policy }.policy.allows(origin, Ask::new(name))
}

// The site engine.

/// The kind of an answer that holds a file.
const FILE: i32 = 0;
/// The kind of an answer that asks for the slash that ends a directory.
const DIR: i32 = 1;
/// The kind of an answer that has nothing to give.
const MISSING: i32 = 2;

/// The handle of an open file, for the client to take over.
#[cfg(unix)]
fn handle_of(file: File) -> usize {
  file.into_raw_fd() as usize
}

#[cfg(windows)]
fn handle_of(file: File) -> usize {
  file.into_raw_handle() as usize
}

/// The open file a handle names.
unsafe fn file_of(handle: usize) -> File {
  #[cfg(unix)]
  unsafe {
    File::from_raw_fd(handle as i32)
  }
  #[cfg(windows)]
  unsafe {
    File::from_raw_handle(handle as _)
  }
}

/// The site of the process, for the client to hold.
#[repr(C)]
pub struct SiteHandle {
  site: Site,
}

/// What a path of the site came to. The kinds are the ones of the header.
#[repr(C)]
pub struct AnswerOut {
  kind: i32,
  mime: Text,
  charset: Text,
  /// The body of a file: the bytes at `at`, unless `handle` is an open file
  /// that holds them. The caller lets either go with
  /// `web0_site_answer_free`.
  at: *mut u8,
  len: usize,
  /// The length of the whole file.
  size: u64,
  /// The open file the body is read from, from its start, or `usize::MAX`
  /// where `at` holds it. The caller takes it over, or `web0_site_answer_free`
  /// closes it.
  handle: usize,
  why: Text,
  denied: i32,
}

/// The handle of an answer whose body is not an open file.
const NO_HANDLE: usize = usize::MAX;

impl AnswerOut {
  fn of(answer: Answer) -> Self {
    match answer {
      Answer::File {
        mime,
        charset,
        size,
        len,
        bytes,
        file,
      } => {
        let (at, handle) = match file {
          Some(file) => (null_mut(), handle_of(file)),
          None => {
            let bytes: Box<[u8]> = bytes.into_boxed_slice();
            (Box::into_raw(bytes) as *mut u8, NO_HANDLE)
          }
        };
        Self {
          kind: FILE,
          mime: Text::kept(mime),
          charset: charset.map_or_else(Text::none, Text::kept),
          at,
          len: len as usize,
          size,
          handle,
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
        size: 0,
        handle: NO_HANDLE,
        why: Text::none(),
        denied: 0,
      },
      Answer::Missing { why, denied } => Self {
        kind: MISSING,
        mime: Text::none(),
        charset: Text::none(),
        at: null_mut(),
        len: 0,
        size: 0,
        handle: NO_HANDLE,
        why: Text::kept(why),
        denied: i32::from(denied),
      },
    }
  }
}

/// Opens the site of `root`. Null where the directory is not one, and `error`
/// says why: a text the crate keeps, for the caller to copy.
///
/// # Safety
///
/// `root` names its bytes; `error` is null, or one span to write.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_site_new(root: Text, error: *mut Text) -> *mut SiteHandle {
  let site = unsafe { text_of(root) }
    .ok_or(SiteError::Text)
    .and_then(Site::new);
  match site {
    Ok(site) => Box::into_raw(Box::new(SiteHandle { site })),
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
pub unsafe extern "C" fn web0_site_free(handle: *mut SiteHandle) {
  if !handle.is_null() {
    drop(unsafe { Box::from_raw(handle) });
  }
}

/// What the path of a URL of the site comes to, for the `range` of the file
/// that starts at `offset` and holds `len` bytes: a `len` of zero is the rest
/// of the file. A `head` answers with the size and reads none of the body. The
/// answer is the caller's: its bytes, or its open file, are let go of with
/// `web0_site_answer_free`.
///
/// # Safety
///
/// `handle` and `path` are null, or what the caller keeps alive for the call,
/// with the bytes their spans name.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_site_read(
  handle: *const SiteHandle,
  path: Text,
  offset: u64,
  len: u64,
  head: bool,
) -> AnswerOut {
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
  AnswerOut::of(handle.site.read(path, Range { offset, len }, head))
}

/// Lets the body of an answer go, where it has any: the bytes, or the open
/// file. Null is allowed, and so is an answer of nothing: the call is the same
/// for every kind.
///
/// # Safety
///
/// `answer` is null, or what `web0_site_read` gave back, its body let go of
/// once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web0_site_answer_free(answer: *mut AnswerOut) {
  let Some(answer) = (unsafe { answer.as_mut() }) else {
    return;
  };
  if answer.handle != NO_HANDLE {
    drop(unsafe { file_of(answer.handle) });
    answer.handle = NO_HANDLE;
  }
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
