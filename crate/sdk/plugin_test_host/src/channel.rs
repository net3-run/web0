//! The channels of the fake host: the functions of the page they hold, the
//! calls that wait, and the registrations of the functions and the methods.

use core::ffi::{CStr, c_void};

use web0_plugin::raw::{self, Env, Host, Slot};

use crate::{
  env,
  state::{FakeChannel, FakeChannelCall, MethodEntry, State, Value, lock_state},
  value::value_of,
};

// The host calls, in the order of the table of the ABI.

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn add_fn(_host: *const Host, desc: *const raw::FnDesc) -> raw::Status {
  let name = unsafe { CStr::from_ptr((*desc).name) };
  lock_state()
    .registered
    .push(name.to_string_lossy().into_owned());
  raw::OK
}

/// The channel a function of the page is kept by, where the context holds one.
pub fn channel_of(state: &State, id: u64) -> Option<usize> {
  state.channel_li.iter().position(|channel| channel.id == id)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn channel_new(
  _env: *mut Env,
  fn_slot: *const Slot,
  out_id: *mut u64,
) -> raw::Status {
  if fn_slot.is_null() || out_id.is_null() {
    return raw::ERR_ARG;
  }
  let slot = unsafe { &*fn_slot };
  let word = match slot.tag {
    raw::TAG_FN | raw::TAG_VALUE => unsafe { slot.u.val },
    _ => return raw::ERR_ARG,
  };
  if !matches!(value_of(word), Some(Value::Fn(_))) {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  state.next_channel_id += 1;
  let id = state.next_channel_id;
  state.channel_li.push(FakeChannel {
    id,
    value: word,
    closed: false,
  });
  unsafe { *out_id = id };
  raw::OK
}

/// Takes one call of a channel the way the sequence of the context would.
fn post_channel(id: u64, desc: *const raw::ChannelDesc, waker: raw::Waker) -> raw::Status {
  if desc.is_null() {
    return raw::ERR_ARG;
  }
  let desc = unsafe { *desc };
  if desc.run.is_none() || desc.drop.is_none() {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  // The switch of the test: a host that refuses the call and takes no
  // descriptor.
  if state.refuse_channel_call {
    return raw::ERR_STATE;
  }
  match channel_of(&state, id) {
    Some(at) if !state.channel_li[at].closed => {}
    _ => return raw::ERR_CLOSED,
  }
  state.channel_call_li.push(FakeChannelCall {
    id,
    data: desc.data as usize,
    run: desc.run,
    drop: desc.drop,
    waker,
    done: false,
  });
  raw::OK
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn channel_call(
  id: u64,
  desc: *const raw::ChannelDesc,
  waker: raw::Waker,
) -> raw::Status {
  post_channel(id, desc, waker)
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn channel_emit(id: u64, desc: *const raw::ChannelDesc) -> raw::Status {
  {
    let mut state = lock_state();
    // The switch of a test: a host that refuses a push, as a context that is
    // going away does.
    if state.refuse_emits > 0 {
      state.refuse_emits -= 1;
      return raw::ERR_STATE;
    }
  }
  post_channel(id, desc, raw::Waker { ctx: 0, wake: None })
}

/// Closes the channel `id`, as the close of a context does: the calls that
/// wait drop their descriptors once, and no push lands after it.
///
/// # Safety
/// `id` is a word the host handed out, and no caller holds the lock.
pub unsafe extern "C" fn channel_drop(id: u64) {
  let mut to_drop = Vec::new();
  {
    let mut state = lock_state();
    state.drop_li.push(id);
    for channel in &mut state.channel_li {
      if channel.id == id {
        channel.closed = true;
      }
    }
    for call in &mut state.channel_call_li {
      if call.id == id && !call.done {
        call.done = true;
        to_drop.push((call.data, call.drop));
      }
    }
  }
  // The descriptor of a call that did not run drops once, outside the lock.
  for (data, drop) in to_drop {
    if let Some(drop) = drop {
      unsafe { drop(data as *mut c_void) };
    }
    lock_state().desc_drops += 1;
  }
}

/// The calls of the channels of the tests the host has not run yet.
pub fn channel_call_count() -> usize {
  lock_state()
    .channel_call_li
    .iter()
    .filter(|call| !call.done)
    .count()
}

/// Runs the calls of the channels the way the sequence of the context would:
/// the run, the drop of the descriptor, then the wake.
pub fn run_channel_calls() {
  let calls: Vec<FakeChannelCall> = {
    let mut state = lock_state();
    let mut calls = Vec::new();
    for call in &mut state.channel_call_li {
      if !call.done {
        call.done = true;
        calls.push(FakeChannelCall {
          id: call.id,
          data: call.data,
          run: call.run,
          drop: call.drop,
          waker: call.waker,
          done: false,
        });
      }
    }
    calls
  };
  for call in calls {
    let value = {
      let state = lock_state();
      state
        .channel_li
        .iter()
        .find(|channel| channel.id == call.id && !channel.closed)
        .map(|channel| channel.value)
    };
    if let (Some(value), Some(run)) = (value, call.run) {
      unsafe { run(env(), value, call.data as *mut c_void) };
    }
    if let Some(drop) = call.drop {
      unsafe { drop(call.data as *mut c_void) };
    }
    lock_state().desc_drops += 1;
    if let Some(wake) = call.waker.wake {
      unsafe { wake(call.waker.ctx) };
    }
  }
}

/// The descriptors of the channels the host dropped, the run or a cancel.
pub fn desc_drops() -> usize {
  lock_state().desc_drops
}

/// Closes every channel of the fake context, as the close of a context does.
pub fn close_channels() {
  let id_li: Vec<u64> = lock_state()
    .channel_li
    .iter()
    .filter(|channel| !channel.closed)
    .map(|channel| channel.id)
    .collect();
  for id in id_li {
    unsafe { channel_drop(id) };
  }
}

/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn add_method(
  _host: *const Host,
  type_id: *const c_void,
  desc: *const raw::FnDesc,
) -> raw::Status {
  let desc = unsafe { &*desc };
  let mut state = lock_state();
  if state.kind_of(type_id as usize).is_none() {
    return raw::ERR_ARG;
  }
  let name = unsafe { CStr::from_ptr(desc.name) }
    .to_string_lossy()
    .into_owned();
  if state
    .method_li
    .iter()
    .any(|method| method.type_id == type_id as usize && method.name == name)
  {
    return raw::ERR_ARG;
  }
  let Some(entry) = desc.entry else {
    return raw::ERR_ARG;
  };
  let arg_tag_li = (0..desc.argc)
    .map(|at| unsafe {
      *desc
        .arg_tag_li
        .add(usize::try_from(at).expect("an argument"))
    })
    .collect();
  state.method_li.push(MethodEntry {
    type_id: type_id as usize,
    name,
    arg_tag_li,
    ret_tag: desc.ret_tag,
    entry,
  });
  raw::OK
}
