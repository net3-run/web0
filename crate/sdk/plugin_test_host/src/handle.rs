//! The handles and resources of the fake host: the table of the kept values,
//! the wrappers of the resources, and the closures of the context.

use core::ffi::{CStr, c_void};

use web0_plugin::raw::{self, Env, Host, Slot};

use crate::{
  state::{Closure, Held, Kept, TypeEntry, Value, lock_state},
  value::{from_slot, none_slot, push, value_of, value_slot},
};

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn add_obj(_host: *const Host, desc: *const raw::ObjDesc) -> raw::Status {
  let desc = unsafe { &*desc };
  let name = unsafe { CStr::from_ptr(desc.type_name) };
  let mut locked = lock_state();
  if locked.kind_of(desc.type_id as usize).is_some() {
    return raw::ERR_ARG;
  }
  locked.obj_li.push(TypeEntry {
    type_id: desc.type_id as usize,
    name: name.to_string_lossy().into_owned(),
    drop: desc.drop,
  });
  raw::OK
}

/// The bytes a handle names: the generation above the slot of the table.
const fn handle_of(at: usize, generation: u32) -> raw::Handle {
  ((generation as u64) << 32) | (at as u64 + 1)
}

/// The slot of a handle, and its generation.
pub fn slot_of(handle: raw::Handle) -> Option<(usize, u32)> {
  let low = (handle as usize) & 0xffff_ffff;
  if low == 0 {
    return None;
  }
  Some((low - 1, (handle >> 32) as u32))
}

/// The identity of the object a private slot belongs to: the wrapper of a resource
/// is one object however many words of the table name it, and any other value of
/// the fake host is its word.
pub fn obj_key(word: raw::Value) -> (u8, usize) {
  match value_of(word) {
    Some(Value::Res(at)) => (1, at),
    Some(Value::Fn(at)) => (2, at),
    _ => (0, word),
  }
}

/// The type of a wrapper, where it is a resource of the type.
pub fn held_of(value: raw::Value, type_id: *const c_void) -> Option<usize> {
  let Some(Value::Res(at)) = value_of(value) else {
    return None;
  };
  let locked = lock_state();
  let held = locked.res_li.get(at)?;
  (held.type_id == type_id as usize).then_some(at)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn own_new(
  _env: *mut Env,
  type_id: *const c_void,
  data: *mut c_void,
  external_size: usize,
  out: *mut Slot,
) -> raw::Status {
  // The bytes of a value are the word of the plugin: past what a resource may
  // report, the host refuses it.
  if external_size > raw::MAX_EXTERNAL_BYTES {
    return raw::ERR_ARG;
  }
  let mut locked = lock_state();
  let Some(kind) = locked.kind_of(type_id as usize) else {
    return raw::ERR_ARG;
  };
  let at = locked.res_li.len();
  locked.res_li.push(Held {
    type_id: type_id as usize,
    ptr: data as usize,
    bytes: external_size,
    drop: kind,
    taken: false,
    shared: 0,
    exclusive: false,
    dropped: 0,
  });
  locked.accounted += external_size;
  locked.value_li.push(Some(Value::Res(at)));
  let word = locked.value_li.len();
  unsafe { *out = value_slot(word) };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn own_take(
  _env: *mut Env,
  value: raw::Value,
  type_id: *const c_void,
  out: *mut *mut c_void,
) -> raw::Status {
  let Some(at) = held_of(value, type_id) else {
    return raw::ERR_ARG;
  };
  let mut locked = lock_state();
  let held = &mut locked.res_li[at];
  if held.taken {
    return raw::ERR_CLOSED;
  }
  if held.exclusive || held.shared != 0 {
    return raw::ERR_BORROW;
  }
  held.taken = true;
  let bytes = held.bytes;
  let ptr = held.ptr;
  locked.accounted -= bytes;
  unsafe { *out = ptr as *mut c_void };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn borrow(
  _env: *mut Env,
  value: raw::Value,
  type_id: *const c_void,
  exclusive: i32,
  out: *mut *mut c_void,
) -> raw::Status {
  let Some(at) = held_of(value, type_id) else {
    return raw::ERR_ARG;
  };
  let mut locked = lock_state();
  let held = &mut locked.res_li[at];
  if held.taken {
    return raw::ERR_CLOSED;
  }
  if exclusive != 0 {
    if held.exclusive || held.shared != 0 {
      return raw::ERR_BORROW;
    }
    held.exclusive = true;
  } else {
    if held.exclusive {
      return raw::ERR_BORROW;
    }
    held.shared += 1;
  }
  let ptr = held.ptr;
  locked.borrow_li.push((at, exclusive != 0));
  unsafe { *out = ptr as *mut c_void };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn attach(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  value: *const Slot,
) -> raw::Status {
  let value = from_slot(unsafe { &*value });
  // The identity of the object before the lock: the key of a wrapper reads the
  // table of the values.
  let object = obj_key(obj);
  lock_state().private_li.insert((object, key), value);
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn attached(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  out: *mut Slot,
) -> raw::Status {
  let object = obj_key(obj);
  let value = lock_state().private_li.get(&(object, key)).cloned();
  let slot = match value {
    Some(value) => {
      let word = push(value);
      value_slot(word)
    }
    None => none_slot(),
  };
  unsafe { *out = slot };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn keep(_env: *mut Env, value: *const Slot) -> raw::Handle {
  let value = from_slot(unsafe { &*value });
  keep_value(value, false)
}

/// One slot of the handle table of the context.
pub fn keep_value(value: Value, weak: bool) -> raw::Handle {
  let mut locked = lock_state();
  let at = if let Some(at) = locked.free_li.pop() {
    let entry = &mut locked.handle_li[at];
    entry.generation = entry.generation % u32::MAX + 1;
    at
  } else {
    locked.handle_li.push(Kept {
      generation: 1,
      weak,
      value: None,
      used: false,
    });
    locked.handle_li.len() - 1
  };
  let entry = &mut locked.handle_li[at];
  entry.used = true;
  entry.weak = weak;
  entry.value = Some(value);
  handle_of(at, entry.generation)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn kept(_env: *mut Env, handle: raw::Handle, out: *mut Slot) -> raw::Status {
  kept_at(handle, false, out)
}

fn kept_at(handle: raw::Handle, weak: bool, out: *mut Slot) -> raw::Status {
  let Some((at, generation)) = slot_of(handle) else {
    return raw::ERR_CLOSED;
  };
  let value = {
    let locked = lock_state();
    let Some(entry) = locked.handle_li.get(at) else {
      return raw::ERR_CLOSED;
    };
    if !entry.used || entry.weak != weak || entry.generation != generation {
      return raw::ERR_CLOSED;
    }
    if weak && locked.collected {
      None
    } else {
      let Some(value) = entry.value.clone() else {
        return raw::ERR_CLOSED;
      };
      Some(value)
    }
  };
  let slot = match value {
    Some(value) => value_slot(push(value)),
    None => none_slot(),
  };
  unsafe { *out = slot };
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn drop_keep(_env: *mut Env, handle: raw::Handle) {
  drop_at(handle, false);
}

/// Lets a handle go, once: the generation of the slot moves on, so a handle no
/// plugin holds is closed.
pub fn drop_at(handle: raw::Handle, weak: bool) {
  let Some((at, generation)) = slot_of(handle) else {
    return;
  };
  {
    let mut locked = lock_state();
    let Some(entry) = locked.handle_li.get_mut(at) else {
      return;
    };
    if !entry.used || entry.weak != weak || entry.generation != generation {
      return;
    }
    entry.used = false;
    entry.value = None;
    entry.generation = entry.generation % u32::MAX + 1;
  }
  lock_state().free_li.push(at);
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn weak_ref(_env: *mut Env, value: *const Slot) -> raw::Handle {
  let value = from_slot(unsafe { &*value });
  keep_value(value, true)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn weak_get(
  _env: *mut Env,
  handle: raw::Handle,
  out: *mut Slot,
) -> raw::Status {
  kept_at(handle, true, out)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn drop_weak(_env: *mut Env, handle: raw::Handle) {
  drop_at(handle, true);
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn create_fn(
  _env: *mut Env,
  desc: *const raw::ClosureDesc,
  out: *mut Slot,
) -> raw::Status {
  let desc = unsafe { &*desc };
  let Some(call) = desc.call else {
    return raw::ERR_ARG;
  };
  let mut locked = lock_state();
  let at = locked.closure_li.len();
  locked.closure_li.push(Some(Closure {
    data: desc.data as usize,
    call,
    drop: desc.drop,
    dropped: 0,
  }));
  locked.value_li.push(Some(Value::Fn(at)));
  let word = locked.value_li.len();
  unsafe { *out = value_slot(word) };
  raw::OK
}

/// The value of a resource goes, as V8 does once the wrapper of it is gone: the
/// host calls the drop of the type, once.
pub fn finalize_res(at: usize) {
  let (ptr, drop) = {
    let mut locked = lock_state();
    let held = &mut locked.res_li[at];
    if held.taken {
      return;
    }
    held.taken = true;
    held.dropped += 1;
    let bytes = held.bytes;
    let taken = (held.ptr, held.drop);
    locked.accounted -= bytes;
    taken
  };
  if let Some(drop) = drop {
    unsafe { drop(ptr as *mut c_void) };
  }
}

/// The JS function of a closure goes, as V8 does once no reference to it is
/// left: the host drops what the closure holds, once.
pub fn finalize_closure(at: usize) {
  let (data, drop) = {
    let mut locked = lock_state();
    let Some(Some(closure)) = locked.closure_li.get_mut(at) else {
      return;
    };
    closure.dropped += 1;
    (closure.data, closure.drop)
  };
  if let Some(drop) = drop {
    unsafe { drop(data as *mut c_void) };
  }
}

/// Registers the plugin with the host of the tests, once: the resources need
/// their types in the table of the host.
pub fn res_at(word: raw::Value) -> usize {
  let Some(Value::Res(at)) = value_of(word) else {
    panic!("the value is a wrapper of a resource");
  };
  at
}
