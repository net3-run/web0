//! What the macros generate: the wrapper of an exported function, the
//! registration of its descriptor, and the one export of the plugin.

use core::{
  ffi::{CStr, c_void},
  mem::size_of,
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
  handle::Resource,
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
#[cfg(feature = "host")]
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

/// Runs one call of a fast entry (0307): `f` reads the arguments of the fast
/// form and answers the scalar. The table of the host, the env of the context
/// and the arena of the call are read only where the call needs them: a scalar
/// signature touches none of them, a string enters the arena, and an error or a
/// panic reads the env once to throw through it.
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
pub unsafe fn fast_run<R, F>(opts: *mut sys::FastApiCallbackOptions, f: F) -> R
where
  R: Default,
  F: FnOnce() -> Result<R, JsError>,
{
  unsafe { finish_fast(opts, guarded(f)) }
}

/// Runs one call of a fast entry whose string arguments keep their bytes in
/// the arena of the call: `f` runs inside it, and the bytes live until the next
/// outermost call. The env of the call is still read only where it throws.
///
/// # Safety
///
/// The same as [`fast_run`], and the bytes `f` borrows live for the call.
#[doc(hidden)]
pub unsafe fn fast_run_arena<R, F>(opts: *mut sys::FastApiCallbackOptions, f: F) -> R
where
  R: Default,
  F: FnOnce() -> Result<R, JsError>,
{
  let call = || {
    let _frame = arena::enter();
    f()
  };
  unsafe { finish_fast(opts, guarded(call)) }
}

/// The answer of a fast entry from its call: the value it made, else the
/// default the fast path never reads after the exception went out.
unsafe fn finish_fast<R: Default>(
  opts: *mut sys::FastApiCallbackOptions,
  result: Result<Result<R, JsError>, Panicked>,
) -> R {
  #[cfg(feature = "fast_count")]
  FAST_ENTRIES.fetch_add(1, Ordering::Relaxed);
  match result {
    Ok(Ok(value)) => value,
    Ok(Err(error)) => {
      unsafe { throw_fast(opts, &error) };
      R::default()
    }
    Err(_) => {
      unsafe { throw_fast(opts, &JsError::error("the plugin panicked")) };
      R::default()
    }
  }
}

/// Throws the exception of a fast call that failed, on the cold path: the env
/// of the call comes from the isolate the options name, and the host throws
/// there as the slow entry does. A call without a context has no env to throw
/// from, which the host reports on the isolate itself where the context went.
#[cold]
unsafe fn throw_fast(opts: *mut sys::FastApiCallbackOptions, error: &JsError) {
  if error.is_pending() {
    return;
  }
  let Some(env) = (unsafe { fast_env(opts) }) else {
    return;
  };
  env.throw(error);
}

/// The env of one fast call, from the isolate the options name: the table of
/// the host and the context the host maps the isolate to.
unsafe fn fast_env(opts: *mut sys::FastApiCallbackOptions) -> Option<Env<'static>> {
  let host = host_table()?;
  let env_of = host.fast_env_of?;
  // SAFETY: the options are the ones of this call.
  let opts = unsafe { opts.as_ref() }?;
  // SAFETY: the host maps the isolate of a live context to its env.
  let raw = unsafe { env_of(opts.isolate) };
  (!raw.is_null()).then(|| unsafe { Env::from_raw(raw, host) })
}

/// Runs one method of a resource on the fast path: the receiver crossed as the
/// first argument, and `f` borrows it for the call. The host checks the type
/// of the receiver and the borrows of the call, as the slow entry does; the
/// host of the method releases the borrow when the entry returns.
///
/// # Safety
///
/// `opts` and `receiver` are the ones V8 passed to the fast entry of this call.
#[doc(hidden)]
pub unsafe fn fast_borrow<T, R, F>(
  opts: *mut sys::FastApiCallbackOptions,
  receiver: *const c_void,
  f: F,
) -> R
where
  T: Resource,
  R: Default,
  F: FnOnce(&T) -> Result<R, JsError>,
{
  let Some((env, box_)) = (unsafe { method_box::<T>(opts, receiver, false) }) else {
    return R::default();
  };
  count_fast();
  let call = || {
    // SAFETY: the host lends the box of a `T` for the call.
    f(unsafe { &*box_.cast::<T>() })
  };
  finish_method(env, guarded(call))
}

/// The same for an exclusive borrow of the receiver.
///
/// # Safety
///
/// The same as [`fast_borrow`].
#[doc(hidden)]
pub unsafe fn fast_borrow_mut<T, R, F>(
  opts: *mut sys::FastApiCallbackOptions,
  receiver: *const c_void,
  f: F,
) -> R
where
  T: Resource,
  R: Default,
  F: FnOnce(&mut T) -> Result<R, JsError>,
{
  let Some((env, box_)) = (unsafe { method_box::<T>(opts, receiver, true) }) else {
    return R::default();
  };
  count_fast();
  let call = || {
    // SAFETY: the host lends the box of a `T` for the call, for writing.
    f(unsafe { &mut *box_.cast::<T>() })
  };
  finish_method(env, guarded(call))
}

/// The box of the receiver of a method, where the host lends it: the type of
/// the wrapper and the borrows of the call are the checks of the slow entry.
unsafe fn method_box<T: Resource>(
  opts: *mut sys::FastApiCallbackOptions,
  receiver: *const c_void,
  exclusive: bool,
) -> Option<(Env<'static>, *mut c_void)> {
  let env = unsafe { fast_env(opts) }?;
  // The slot the slow entry fills for a receiver: the word of the wrapper
  // object, which the host checks against the type of the method.
  let slot = sys::Slot {
    tag: sys::TAG_RES,
    u: sys::SlotU {
      val: receiver as sys::Value,
    },
  };
  match env.borrow_slot::<T>(&slot, exclusive) {
    Ok(box_) => Some((env, box_)),
    Err(error) => {
      if !error.is_pending() {
        env.throw(&error);
      }
      None
    }
  }
}

/// The answer of a method of a resource from its call.
fn finish_method<R: Default>(env: Env<'_>, result: Result<Result<R, JsError>, Panicked>) -> R {
  match result {
    Ok(Ok(value)) => value,
    Ok(Err(error)) => {
      if !error.is_pending() {
        env.throw(&error);
      }
      R::default()
    }
    Err(_) => {
      env.throw(&JsError::error("the plugin panicked"));
      R::default()
    }
  }
}

/// Counts one call of a fast entry, where the test feature is on.
fn count_fast() {
  #[cfg(feature = "fast_count")]
  FAST_ENTRIES.fetch_add(1, Ordering::Relaxed);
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
/// host. Both tables must be the ones of this ABI.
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
  let size = size_of::<sys::Plugin>() as u32;
  // The host allocates the table of this ABI; one of another length is no
  // table to fill.
  if out.struct_size != size {
    return sys::ERR_ABI;
  }
  out.abi_version = sys::ABI_VERSION;
  out.plugin_name = name.as_ptr();
  out.register_fn = Some(register_fn);
  out.context_created = context_created;
  out.context_destroyed = context_destroyed;
  // SAFETY: the table is the one the host made, for the process.
  unsafe { set_host(host as *const sys::Host) };
  sys::OK
}
