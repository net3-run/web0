//! The keep-alive of the host (2003).
//!
//! A plugin that holds something the app has to outlive a window with holds a
//! [`KeepAliveGuard`] for it: the constructor counts one demand of the context
//! of the call, and the drop gives it back. The host counts the demands of a
//! context, and the close of the context drops the ones that were not released,
//! so a guard that never drops leaks nothing.

use core::marker::PhantomData;

use web0_plugin_sys as sys;

use crate::{
  env::{call_env, host_table},
  error::HostError,
};

/// One keep-alive demand of the context that made it.
///
/// The guard belongs to the thread of its context: the env it names is the one
/// of the call that made it, and no other thread reads that env. A resource
/// that keeps the app up holds one, and lets it go when the resource goes.
#[must_use = "a keep-alive guard gives its demand back when it drops"]
pub struct KeepAliveGuard {
  env: *mut sys::Env,
  _not_send: PhantomData<*mut ()>,
}

impl KeepAliveGuard {
  /// Counts one demand of the context of the call under way.
  ///
  /// # Errors
  ///
  /// The call runs outside a context, the host of this ABI has no keep-alive, or
  /// the host no longer holds the context.
  pub fn add() -> Result<Self, HostError> {
    let env = call_env().ok_or_else(HostError::state)?;
    let add = host_table().ok_or_else(HostError::abi)?.keep_alive_add;
    // SAFETY: the env is the one of the call under way, and it lives until the
    // entry returns.
    HostError::of_status(unsafe { add(env) })?;
    Ok(Self {
      env,
      _not_send: PhantomData,
    })
  }
}

impl Drop for KeepAliveGuard {
  fn drop(&mut self) {
    // A demand lives while a host is in: the drop reads the static and skips
    // where no host is, for a guard that outlived the table of a test.
    let Some(host) = host_table() else {
      return;
    };
    // SAFETY: the guard is held by a resource of the context whose env it
    // names, so the env is alive when the drop runs. A context that closes
    // first clears its demands itself, and the release answers CLOSED, which
    // is expected and dropped here. The guard must never sit in a thread-local
    // or a static that outlives its context: no other place may keep one.
    let _ = unsafe { (host.keep_alive_release)(self.env) };
  }
}
