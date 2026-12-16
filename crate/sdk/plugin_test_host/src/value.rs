//! The value table of the fake host: the values it keeps, the obj and arr
//! families, and the slots the values cross in.

use core::{
  ffi::{c_char, c_void},
  slice,
};
use std::collections::BTreeMap;

use web0_plugin::raw::{self, Env, Slot, SlotU, Str, Tag};

use crate::{
  env,
  state::{Thrown, Value, buf_bytes, lock_state},
};

pub fn value_of(word: raw::Value) -> Option<Value> {
  let state = lock_state();
  let at = word.checked_sub(1)?;
  state.value_li.get(at).cloned().flatten()
}

pub fn push(value: Value) -> raw::Value {
  let mut state = lock_state();
  state.value_li.push(Some(value));
  state.value_li.len()
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn key_intern(_env: *mut Env, key: *const c_char, len: usize) -> u32 {
  let bytes = unsafe { slice::from_raw_parts(key.cast::<u8>(), len) };
  let text = String::from_utf8_lossy(bytes).into_owned();
  let mut state = lock_state();
  if let Some(at) = state.key_li.iter().position(|key| *key == text) {
    return u32::try_from(at).expect("a short table") + 1;
  }
  state.key_li.push(text);
  u32::try_from(state.key_li.len()).expect("a short table")
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn obj_new(_env: *mut Env) -> raw::Value {
  push(Value::Obj(BTreeMap::new()))
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn obj_get(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  tag: Tag,
  out: *mut Slot,
) -> raw::Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  let Some(value) = value_of(obj) else {
    return raw::ERR_ARG;
  };
  let key_text = {
    let state = lock_state();
    state
      .key_li
      .get(usize::try_from(key).expect("a key").saturating_sub(1))
      .cloned()
  };
  match value {
    // An array owns `length` and its elements; the named properties are none
    // of the fake host's business.
    Value::Arr(items) => {
      if key_text.as_deref() == Some("length") {
        let len = u32::try_from(items.len()).expect("a short array");
        to_slot(&Value::U32(len), raw::TAG_U32, out);
      }
      raw::OK
    }
    Value::Obj(map) => {
      let Some(value) = map.get(&key) else {
        return raw::OK;
      };
      to_slot(value, tag, out);
      raw::OK
    }
    _ => raw::ERR_ARG,
  }
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn obj_set(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  value: *const Slot,
) -> raw::Status {
  let value = from_slot(unsafe { &*value });
  let mut state = lock_state();
  let Some(Some(Value::Obj(map))) = state.value_li.get_mut(obj.saturating_sub(1)) else {
    return raw::ERR_ARG;
  };
  map.insert(key, value);
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn arr_new(_env: *mut Env, len: u32) -> raw::Value {
  push(Value::Arr(vec![
    None;
    usize::try_from(len).expect("a length")
  ]))
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn arr_get(
  env: *mut Env,
  arr: raw::Value,
  at: u32,
  tag: Tag,
  out: *mut Slot,
) -> raw::Status {
  unsafe { arr_get_batch(env, arr, at, tag, out, 1) }
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn arr_get_batch(
  _env: *mut Env,
  arr: raw::Value,
  at: u32,
  tag: Tag,
  out: *mut Slot,
  len: u32,
) -> raw::Status {
  if len == 0 {
    return raw::OK;
  }
  if out.is_null() {
    return raw::ERR_ARG;
  }
  let Some(Value::Arr(items)) = value_of(arr) else {
    return raw::ERR_ARG;
  };
  let at = usize::try_from(at).expect("an index");
  let len = usize::try_from(len).expect("a length");
  for i in 0..len {
    let slot = unsafe { &mut *out.add(i) };
    *slot = none_slot();
    if let Some(Some(value)) = items.get(at + i) {
      to_slot(value, tag, slot);
    }
  }
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn arr_set(
  env: *mut Env,
  arr: raw::Value,
  at: u32,
  value: *const Slot,
) -> raw::Status {
  unsafe { arr_set_batch(env, arr, at, value, 1) }
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn arr_set_batch(
  _env: *mut Env,
  arr: raw::Value,
  at: u32,
  value_li: *const Slot,
  len: u32,
) -> raw::Status {
  if len == 0 {
    return raw::OK;
  }
  if value_li.is_null() {
    return raw::ERR_ARG;
  }
  let at = usize::try_from(at).expect("an index");
  let len = usize::try_from(len).expect("a length");
  // The slots are read outside the state lock: a value of the table locks it.
  let value_li: Vec<Value> = (0..len)
    .map(|i| from_slot(unsafe { &*value_li.add(i) }))
    .collect();
  let mut state = lock_state();
  let Some(Some(Value::Arr(items))) = state.value_li.get_mut(arr.saturating_sub(1)) else {
    return raw::ERR_ARG;
  };
  let end = at + len;
  if items.len() < end {
    items.resize(end, None);
  }
  for (i, value) in value_li.into_iter().enumerate() {
    items[at + i] = Some(value);
  }
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn throw_error(
  _env: *mut Env,
  kind: raw::ErrKind,
  message: *const c_char,
  message_len: usize,
  class_name: *const c_char,
  class_name_len: usize,
  code: i32,
  has_code: i32,
) {
  let text = |ptr: *const c_char, len: usize| {
    if ptr.is_null() {
      return String::new();
    }
    let bytes = unsafe { slice::from_raw_parts(ptr.cast::<u8>(), len) };
    String::from_utf8_lossy(bytes).into_owned()
  };
  let thrown = Thrown {
    kind,
    message: text(message, message_len),
    class: text(class_name, class_name_len),
    code: (has_code != 0).then_some(code),
  };
  lock_state().thrown = Some(thrown);
}

/// The text the host records as the exception of a call of a function of the
/// page.
pub fn throw_in_call(kind: raw::ErrKind, message: &str) -> raw::Status {
  lock_state().thrown = Some(Thrown {
    kind,
    message: message.to_owned(),
    class: String::new(),
    code: None,
  });
  raw::THROW
}

/// The text of the exception the host recorded, where the plugin asked for it:
/// the bytes stay with the slot table for the call.
unsafe fn fill_thrown_message(thrown_message: *mut Str) {
  if thrown_message.is_null() {
    return;
  }
  let message = lock_state()
    .thrown
    .as_ref()
    .map(|thrown| thrown.message.clone())
    .unwrap_or_default();
  let text: Box<str> = message.into();
  let (data, len) = (text.as_ptr().cast::<c_char>(), text.len());
  lock_state().retain_li.push(text);
  unsafe {
    *thrown_message = Str { data, len };
  }
}

/// The value a slot of a call of the fake host names.
pub fn slot_value(slot: &Slot) -> Option<Value> {
  match slot.tag {
    raw::TAG_NONE => Some(Value::None),
    raw::TAG_VALUE | raw::TAG_FN => value_of(unsafe { slot.u.val }),
    _ => Some(from_slot(slot)),
  }
}

/// Calls a function of the page the fake host keeps: the closure of a
/// `Value::Fn`, entered with the slots of the call.
/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn value_call(
  env: *mut Env,
  fn_slot: *const Slot,
  recv: *const Slot,
  arg_li: *const Slot,
  argc: u32,
  ret_tag: Tag,
  ret: *mut Slot,
  thrown_message: *mut Str,
) -> raw::Status {
  if fn_slot.is_null() || ret.is_null() || (argc != 0 && arg_li.is_null()) {
    return raw::ERR_ARG;
  }
  if !recv.is_null() {
    let receiver = unsafe { slot_value(&*recv) }.unwrap_or(Value::None);
    lock_state().last_this = Some(receiver);
  }
  let word = unsafe {
    match (*fn_slot).tag {
      raw::TAG_FN | raw::TAG_VALUE => (*fn_slot).u.val,
      _ => return raw::ERR_ARG,
    }
  };
  // The arguments cross as values of the call, as an argument of another type
  // does.
  let mut slot_li = Vec::with_capacity(usize::try_from(argc).unwrap_or(0));
  for at in 0..argc {
    let slot = unsafe { &*arg_li.add(usize::try_from(at).expect("an argument")) };
    let value = slot_value(slot).unwrap_or(Value::None);
    slot_li.push(value_slot(push(value)));
  }
  let Some(Value::Fn(at)) = value_of(word) else {
    return throw_in_call(raw::ERR_KIND_TYPE, "wants function, got value");
  };
  let (call, data) = {
    let locked = lock_state();
    match locked.closure_li.get(at).and_then(Option::as_ref) {
      Some(closure) => (closure.call, closure.data),
      None => return throw_in_call(raw::ERR_KIND_TYPE, "the function is closed"),
    }
  };
  // The callback of a test that calls the plugin again, with the receiver of
  // the outer call: the borrows of the call under way are still held.
  let mut state = lock_state();
  state.value_calls += 1;
  let override_target = state.value_call_override;
  drop(state);
  if let Some((entry, receiver)) = override_target {
    let mut nested_li = vec![res_slot(receiver)];
    nested_li.extend(slot_li.iter().copied());
    let mut nested_ret = none_slot();
    let nested_argc = u32::try_from(nested_li.len()).expect("a short list");
    // SAFETY: the slots are of this call, and the entry is the one of the
    // plugin.
    let status = unsafe { entry(env, nested_li.as_ptr(), nested_argc, &mut nested_ret) };
    if status != raw::OK {
      unsafe { fill_thrown_message(thrown_message) };
      return status;
    }
    let value = from_slot(&nested_ret);
    let mut out = none_slot();
    to_slot(&value, ret_tag, &mut out);
    unsafe { *ret = out };
    return raw::OK;
  }
  let mut closure_ret = none_slot();
  let status = unsafe {
    call(
      env,
      data as *mut c_void,
      slot_li.as_ptr(),
      argc,
      &mut closure_ret,
    )
  };
  if status != raw::OK {
    unsafe { fill_thrown_message(thrown_message) };
    return status;
  }
  // The answer of the closure goes back as the tag the plugin asked for. An
  // undefined answer leaves the slot empty and answers OK, as the host of a
  // page does: the plugin's type decides whether nothing is a value.
  let value = from_slot(&closure_ret);
  let mut out = none_slot();
  to_slot(&value, ret_tag, &mut out);
  unsafe { *ret = out };
  raw::OK
}

/// The entry a value call of the tests runs in place of the closure, and the
/// receiver it gets: a callback that calls the plugin again while a borrow of
/// the plugin is alive.
pub fn set_value_call_override(entry: raw::Entry, receiver: raw::Value) {
  lock_state().value_call_override = Some((entry, receiver));
}

/// Clears the override of the value calls.
pub fn clear_value_call_override() {
  lock_state().value_call_override = None;
}

/// The slot of a wrapper object, as an argument of `TAG_RES`.
pub fn res_slot(word: raw::Value) -> Slot {
  Slot {
    tag: raw::TAG_RES,
    u: SlotU { val: word },
  }
}

pub fn none_slot() -> Slot {
  Slot {
    tag: raw::TAG_NONE,
    u: SlotU { u64: 0 },
  }
}

pub fn u32_slot(value: u32) -> Slot {
  Slot {
    tag: raw::TAG_U32,
    u: SlotU { u32: value },
  }
}

pub fn i32_slot(value: i32) -> Slot {
  Slot {
    tag: raw::TAG_I32,
    u: SlotU { i32: value },
  }
}

pub fn i64_slot(value: i64) -> Slot {
  Slot {
    tag: raw::TAG_I64,
    u: SlotU { i64: value },
  }
}

pub fn u64_slot(value: u64) -> Slot {
  Slot {
    tag: raw::TAG_U64,
    u: SlotU { u64: value },
  }
}

pub fn bool_slot(value: bool) -> Slot {
  Slot {
    tag: raw::TAG_BOOL,
    u: SlotU {
      b: i32::from(value),
    },
  }
}

pub fn f64_slot(value: f64) -> Slot {
  Slot {
    tag: raw::TAG_F64,
    u: SlotU { f64: value },
  }
}

pub fn str_slot(text: &str) -> Slot {
  Slot {
    tag: raw::TAG_STR,
    u: SlotU {
      str: Str {
        data: text.as_ptr().cast(),
        len: text.len(),
      },
    },
  }
}

pub fn value_slot(word: raw::Value) -> Slot {
  Slot {
    tag: raw::TAG_VALUE,
    u: SlotU { val: word },
  }
}

/// What the fake host makes of a value for a slot of `tag`.
pub(crate) fn to_slot(value: &Value, tag: Tag, out: &mut Slot) {
  // A container, a resource, a function or a buffer asked for as a value
  // crosses as the word of a value of the table: the plugin reads it back
  // with the same word.
  if tag == raw::TAG_VALUE
    && matches!(
      value,
      Value::Arr(_) | Value::Obj(_) | Value::Res(_) | Value::Fn(_) | Value::Buf(_)
    )
  {
    out.tag = raw::TAG_VALUE;
    out.u.val = push(value.clone());
    return;
  }
  match (value, tag) {
    (Value::Bool(value), raw::TAG_BOOL) => {
      out.tag = raw::TAG_BOOL;
      out.u.b = i32::from(*value);
    }
    (Value::I32(value), raw::TAG_I32) => {
      out.tag = raw::TAG_I32;
      out.u.i32 = *value;
    }
    (Value::U32(value), raw::TAG_U32) => {
      out.tag = raw::TAG_U32;
      out.u.u32 = *value;
    }
    (Value::F64(value), raw::TAG_F64) => {
      out.tag = raw::TAG_F64;
      out.u.f64 = *value;
    }
    (Value::I64(value), raw::TAG_I64) => {
      out.tag = raw::TAG_I64;
      out.u.i64 = *value;
    }
    (Value::U64(value), raw::TAG_U64) => {
      out.tag = raw::TAG_U64;
      out.u.u64 = *value;
    }
    (Value::Str(value), raw::TAG_STR) => {
      // The bytes of the slot outlive the value the table holds.
      let text: Box<str> = value.as_str().into();
      let (data, len) = (text.as_ptr().cast::<c_char>(), text.len());
      lock_state().retain_li.push(text);
      out.tag = raw::TAG_STR;
      out.u.str = Str { data, len };
    }
    (Value::Buf(at), raw::TAG_BUF | raw::TAG_BUF_MUT) => {
      let state = lock_state();
      let Some(buf) = state.buf_li.get(*at) else {
        out.tag = raw::TAG_NONE;
        return;
      };
      // A buffer to write must be one no one else may change under the borrow:
      // no other thread, no resize, and no pin that outlives the call.
      if tag == raw::TAG_BUF_MUT
        && (buf.shared || buf.detached || buf.immutable || buf.resizable || buf.pins != 0)
      {
        out.tag = raw::TAG_NONE;
        return;
      }
      let (data, len) = buf_bytes(buf);
      drop(state);
      out.tag = tag;
      out.u.buf = raw::Buf { data, len };
    }
    _ => out.tag = raw::TAG_NONE,
  }
}

/// What the fake host keeps of a slot.
pub fn from_slot(slot: &Slot) -> Value {
  match slot.tag {
    raw::TAG_BOOL => Value::Bool(unsafe { slot.u.b != 0 }),
    raw::TAG_I32 => Value::I32(unsafe { slot.u.i32 }),
    raw::TAG_U32 => Value::U32(unsafe { slot.u.u32 }),
    raw::TAG_I64 => Value::I64(unsafe { slot.u.i64 }),
    raw::TAG_U64 => Value::U64(unsafe { slot.u.u64 }),
    raw::TAG_F64 => Value::F64(unsafe { slot.u.f64 }),
    raw::TAG_STR => {
      let (data, len) = unsafe { (slot.u.str.data, slot.u.str.len) };
      if data.is_null() {
        return Value::Str(String::new());
      }
      let bytes = unsafe { slice::from_raw_parts(data.cast::<u8>(), len) };
      Value::Str(String::from_utf8_lossy(bytes).into_owned())
    }
    raw::TAG_VALUE => value_of(unsafe { slot.u.val }).unwrap_or(Value::None),
    _ => Value::None,
  }
}

/// The word of the key `text`, interned once.
pub fn key_of(text: &str) -> u32 {
  // SAFETY: the bytes live for the call, and the host keeps its own copy.
  unsafe { key_intern(env(), text.as_ptr().cast(), text.len()) }
}
