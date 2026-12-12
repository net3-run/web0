//! What the macros generate: the wrapper of an exported function, the
//! registration of its descriptor, and the one export of the plugin.

use core::{
  ffi::{CStr, c_char, c_void},
  mem::{offset_of, size_of},
  slice, str,
};
#[cfg(panic = "unwind")]
use std::panic::{AssertUnwindSafe, catch_unwind};
#[cfg(feature = "fast_count")]
use std::sync::atomic::{AtomicU64, Ordering};

use web0_plugin_sys as sys;

use crate::{
  arena,
  env::{ArgLi, Env, enter_call, host_table, set_host as install_host},
  error::JsError,
};

/// The fast entries the plugin ran, for the host test of the SDK (0310). The
/// production build pays nothing: the counter is behind a feature the example
/// plugin alone turns on.
#[cfg(feature = "fast_count")]
static FAST_ENTRIES: AtomicU64 = AtomicU64::new(0);

/// The number of fast entries the plugin ran (0310).
#[cfg(feature = "fast_count")]
#[doc(hidden)]
#[must_use]
pub fn fast_entries() -> u64 {
  FAST_ENTRIES.load(Ordering::Relaxed)
}

/// Zeros the counter of the fast entries (0310).
#[cfg(feature = "fast_count")]
#[doc(hidden)]
pub fn fast_entries_reset() {
  FAST_ENTRIES.store(0, Ordering::Relaxed);
}

/// Hands the table of the host to the SDK. The first table wins.
///
/// # Safety
///
/// `host` is the table the host handed to `web0_plugin_main`.
#[doc(hidden)]
pub unsafe fn set_host(host: *const sys::Host) -> bool {
  // SAFETY: the caller is the entry of the plugin, whose host made the table.
  unsafe { install_host(host) }
}

/// Runs one call of an exported function, or of a closure: clears the arena of
/// the thread, hands the arguments to `f`, and writes the slot it answers with,
/// else throws and answers THROW.
///
/// # Safety
///
/// The pointers are the ones the host passes to an entry, and they live for the
/// call.
pub unsafe fn run<F>(
  raw_env: *mut sys::Env,
  arg_li: *const sys::Slot,
  argc: u32,
  ret: *mut sys::Slot,
  name: &'static str,
  f: F,
) -> sys::Status
where
  F: for<'scope> FnOnce(&Env<'scope>, ArgLi<'scope>) -> Result<sys::Slot, JsError>,
{
  let Some(host) = host_table() else {
    return sys::ERR_ARG;
  };
  if ret.is_null() {
    return sys::ERR_ARG;
  }
  // SAFETY: the env is the one of the call, and the host made it.
  let env = unsafe { Env::from_raw(raw_env, host) };
  // SAFETY: the host filled `argc` slots, or none at all.
  let slot_li: &[sys::Slot] = if arg_li.is_null() || argc == 0 {
    &[]
  } else {
    unsafe { slice::from_raw_parts(arg_li, argc as usize) }
  };
  // The env of the call under way, which the drop of a handle reads.
  let frame = enter_call(raw_env);
  // The frame of the call: the bytes of a returned `String` live until the
  // next outermost call, and a call nested in this one leaves them. It enters
  // inside the guard, so a borrow of the arena that fails cannot unwind across
  // the boundary of the entry.
  let call = || {
    let _frame = arena::enter();
    f(&env, ArgLi::new(env, name, slot_li))
  };
  let status = match guarded(call) {
    Ok(Ok(slot)) => {
      // SAFETY: the host passes a slot to write the return value into.
      unsafe { *ret = slot };
      sys::OK
    }
    Ok(Err(error)) => {
      if !error.is_pending() {
        env.throw(&error);
      }
      sys::THROW
    }
    Err(_) => {
      env.throw(&JsError::error("the plugin panicked"));
      sys::THROW
    }
  };
  drop(frame);
  status
}

/// The panic an entry caught: a zero sized marker, the payload itself being
/// of no use to the page.
#[doc(hidden)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Panicked;

/// Runs `f` with the exception of a panic caught where the plugin is built to
/// unwind. Every call of the host into the plugin, and every drop of a block
/// the host owns, runs under it: a panic must not unwind across the ABI.
#[doc(hidden)]
pub fn guarded<R>(f: impl FnOnce() -> R) -> Result<R, Panicked> {
  #[cfg(panic = "unwind")]
  {
    catch_unwind(AssertUnwindSafe(f)).map_err(|_payload| Panicked)
  }
  #[cfg(not(panic = "unwind"))]
  {
    Ok(f())
  }
}

/// Runs `f` with the text of a panic, where the plugin is built to unwind. A
/// closure of the UI thread answers the text its panic carried to the future
/// of the plugin, rather than a generic one.
pub(crate) fn guarded_text<R>(f: impl FnOnce() -> R) -> Result<R, String> {
  #[cfg(panic = "unwind")]
  {
    catch_unwind(AssertUnwindSafe(f)).map_err(|payload| {
      payload
        .downcast_ref::<&str>()
        .map(|text| (*text).to_owned())
        .or_else(|| payload.downcast_ref::<String>().cloned())
        .unwrap_or_else(|| "the task of the UI panicked".to_owned())
    })
  }
  #[cfg(not(panic = "unwind"))]
  {
    Ok(f())
  }
}

/// Runs one call of a fast entry (0307): the env of the call comes from the
/// isolate the options of the call name, and `f` reads the arguments of the
/// fast form and answers the scalar. Where the call throws, the entry answers
/// `zero`, and the exception pending on the isolate is the one the page reads.
///
/// An exception thrown here is never turned into a second call of the
/// function: the fast path enters the C function after the types are checked,
/// and once it threw through the isolate, Turboshaft reads the exception slot
/// and propagates it, without a fallback to the slow path. The contexts that
/// bind plugin functions are the pages and the workers, each with a
/// `PluginContext`; the main script isolate binds none, so a bound entry has an
/// env until its context closes, and the host throws there.
///
/// # Safety
///
/// `opts` is the one V8 passed to the fast entry of this call, and `f` borrows
/// the bytes of its arguments, which live for the call.
#[doc(hidden)]
pub unsafe fn fast_run<R, F>(opts: *mut sys::FastApiCallbackOptions, zero: R, f: F) -> R
where
  F: for<'scope> FnOnce(&Env<'scope>) -> Result<R, JsError>,
{
  let Some(host) = host_table() else {
    return zero;
  };
  let Some(env_of) = host.fast_env_of else {
    return zero;
  };
  if opts.is_null() {
    return zero;
  }
  // SAFETY: the options are the ones of this call.
  let raw_env = unsafe { env_of((*opts).isolate) };
  if raw_env.is_null() {
    // The host threw the exception of a context that is gone; the answer is
    // the default the fast path never reads.
    return zero;
  }
  #[cfg(feature = "fast_count")]
  FAST_ENTRIES.fetch_add(1, Ordering::Relaxed);
  // SAFETY: the env is the one of the call, and the host made it.
  let env = unsafe { Env::from_raw(raw_env, host) };
  // The env of the call under way, which the drop of a handle reads.
  let frame = enter_call(raw_env);
  // The frame of the call, inside the guard: a borrow of the arena that fails
  // cannot unwind across the boundary of the entry.
  let call = || {
    let _frame = arena::enter();
    f(&env)
  };
  let value = match guarded(call) {
    Ok(Ok(value)) => value,
    Ok(Err(error)) => {
      if !error.is_pending() {
        env.throw(&error);
      }
      zero
    }
    Err(_) => {
      env.throw(&JsError::error("the plugin panicked"));
      zero
    }
  };
  drop(frame);
  value
}

/// The text of the one byte string of a fast call, read where V8 keeps the
/// bytes, without a copy where they are ASCII. A byte of Latin-1 is
/// transcoded into the arena of the call, as the slow path reads the same JS
/// text as UTF-8.
///
/// # Safety
///
/// `raw` is the pointer V8 passed to the fast entry of this call, and the
/// bytes of it live for the call, which is the lifetime the caller picks.
#[doc(hidden)]
pub unsafe fn fast_text<'call>(raw: *const sys::FastOneByteString) -> Result<&'call str, JsError> {
  let Some(string) = (unsafe { raw.as_ref() }) else {
    return Err(JsError::error("the string has no bytes"));
  };
  if string.data.is_null() {
    // An empty string crosses with no bytes, as the slow path reads it.
    if string.len == 0 {
      return Ok("");
    }
    return Err(JsError::error("the string has no bytes"));
  }
  // SAFETY: the bytes of the string live for the call.
  let bytes = unsafe { slice::from_raw_parts(string.data, string.len as usize) };
  if bytes.is_ascii() {
    // ASCII is UTF-8 as it stands: the bytes are the text.
    return Ok(unsafe { str::from_utf8_unchecked(bytes) });
  }
  // The one byte form of a JS string is Latin-1: each byte is the code point
  // of the text it stands for, and the text crosses as UTF-8, written into
  // the arena of the call.
  let (data, len) = arena::retain_latin1(bytes);
  // SAFETY: the arena keeps the bytes until the next outermost call, and the
  // transcode wrote UTF-8.
  Ok(unsafe { str::from_utf8_unchecked(slice::from_raw_parts(data, len)) })
}

/// The error of one argument of a fast call, with the place in front of its
/// message, as the slow path writes it. An exception the host threw already
/// keeps its own text.
#[doc(hidden)]
pub fn arg_error(error: JsError, name: &str, at: &str) -> JsError {
  if error.is_pending() {
    error
  } else {
    error.at(&format!("{name}: the argument \"{at}\""))
  }
}

/// Registers the descriptors of the plugin, one by one: the functions, then the
/// resource types, then the methods of those types. A method names the
/// `type_id` of its type, the address of the static of the plugin that names
/// it.
///
/// # Safety
///
/// `host` is the table of the host, and the descriptors live for the process.
pub unsafe fn register(
  host: *const sys::Host,
  fn_li: &[&'static sys::FnDesc],
  obj_li: &[&'static sys::ObjDesc],
  method_li: &[(usize, &'static sys::FnDesc)],
) -> sys::Status {
  let Some(host) = (unsafe { host.as_ref() }) else {
    return sys::ERR_ARG;
  };
  let (Some(add_fn), Some(add_obj)) = (host.add_fn, host.add_obj) else {
    return sys::ERR_ARG;
  };
  for desc in fn_li {
    // SAFETY: the host takes the descriptor of the plugin, which lives on.
    let status = unsafe { add_fn(host, *desc) };
    if status != sys::OK {
      return status;
    }
  }
  for desc in obj_li {
    // SAFETY: the host takes the descriptor of the plugin, which lives on.
    let status = unsafe { add_obj(host, *desc) };
    if status != sys::OK {
      return status;
    }
  }
  if !method_li.is_empty() {
    // The methods of a type are a group of the ABI of 0308: a host without it
    // refuses the registration, so a method is never silently dropped.
    if sys::callback_check(host) != sys::OK {
      return sys::ERR_ABI;
    }
    let Some(add_method) = host.add_method else {
      return sys::ERR_ABI;
    };
    for (type_id, desc) in method_li {
      // SAFETY: the id names the static of the type, and the descriptor of the
      // method lives on.
      let status = unsafe { add_method(host, *type_id as *const c_void, *desc) };
      if status != sys::OK {
        return status;
      }
    }
  }
  sys::OK
}

/// Fills the table of the plugin the host allocated and keeps the table of the
/// host. The calls of the life of a context go into the table where it is long
/// enough to hold them.
///
/// # Safety
///
/// The pointers are the ones the host passes to `web0_plugin_main`.
pub unsafe fn main(
  host: *const sys::Host,
  out: *mut sys::Plugin,
  name: &'static CStr,
  register_fn: sys::Register,
  context_created: Option<sys::ContextFn>,
  context_destroyed: Option<sys::Release>,
) -> sys::Status {
  let (Some(host), Some(out)) = (unsafe { host.as_ref() }, unsafe { out.as_mut() }) else {
    return sys::ERR_ARG;
  };
  let status = sys::host_check(host);
  if status != sys::OK {
    return status;
  }
  // The host allocated `out` with the bytes it carries; the plugin fills what
  // fits and writes back what it filled.
  let size = out.struct_size.min(size_of::<sys::Plugin>() as u32);
  let need_name = sys::field_end::<*const c_char>(offset_of!(sys::Plugin, plugin_name));
  let need_register = sys::field_end::<Option<sys::Register>>(offset_of!(sys::Plugin, register_fn));
  // The table must hold the name and the one entry the host calls; a shorter
  // one is an ABI this plugin cannot answer.
  if (size as usize) < need_name.max(need_register) {
    return sys::ERR_ABI;
  }
  // The host zeroed the table it allocated; the plugin fills the fields it
  // carries and writes back how many bytes it filled.
  out.struct_size = size;
  out.abi_version = sys::ABI_VERSION;
  out.plugin_name = name.as_ptr();
  out.register_fn = Some(register_fn);
  // The two calls of the life of a context are the tail of the table: a host of
  // before them allocated a shorter one, which gets neither.
  let need_created =
    sys::field_end::<Option<sys::ContextFn>>(offset_of!(sys::Plugin, context_created));
  let need_destroyed =
    sys::field_end::<Option<sys::Release>>(offset_of!(sys::Plugin, context_destroyed));
  if (size as usize) >= need_destroyed {
    out.context_created = context_created;
    out.context_destroyed = context_destroyed;
  } else if (size as usize) >= need_created {
    out.context_created = context_created;
  }
  // SAFETY: the table is the one the host made, for the process.
  unsafe { set_host(host as *const sys::Host) };
  sys::OK
}
