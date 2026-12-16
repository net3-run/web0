//! The futures of the fake host: the waker the plugin gets, and the blocking
//! work it runs on a thread of the pool.

use core::ffi::c_void;
use std::thread::spawn;

use web0_plugin::raw::{self, Env};

use crate::state::lock_state;

/// The wake of a future of the plugin (0306): the id of the future waits in the
/// list the test drains, as the host posts one poll of it.
/// # Safety
/// The word is the one the ABI hands the waker, and it names nothing here.
pub unsafe extern "C" fn wake_waker(ctx: u64) {
  lock_state().wake_li.push(ctx);
}

/// The work of the plugin on a thread of the pool: the thread of the test runs
/// it and then drops it, as the host does, and the test joins it.
/// # Safety
/// The pointers are the ones the ABI hands this entry, and they live
/// for the call.
pub unsafe extern "C" fn spawn_blocking(
  _env: *mut Env,
  desc: *const raw::BlockingDesc,
) -> raw::Status {
  if desc.is_null() {
    return raw::ERR_ARG;
  }
  // SAFETY: the plugin hands the descriptor for the call, and the data lives
  // until the drop the thread runs.
  let desc = unsafe { *desc };
  let (run, drop, data) = (desc.run, desc.drop, desc.data as usize);
  let mut state = lock_state();
  state.spawn_calls += 1;
  // The switch of the test: a host that refuses the work, which leaves the
  // block and the closure with the plugin.
  if state.refuse_spawn {
    return raw::ERR_ARG;
  }
  let handle = spawn(move || {
    let data = data as *mut c_void;
    if let Some(run) = run {
      // SAFETY: the host runs the work of the plugin once, on this thread.
      unsafe { run(data) };
    }
    if let Some(drop) = drop {
      // SAFETY: the host drops the block of the plugin once, after the work.
      unsafe { drop(data) };
    }
  });
  state.thread_li.push(handle);
  raw::OK
}
