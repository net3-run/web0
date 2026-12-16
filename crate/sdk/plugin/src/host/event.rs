use core::{ffi::c_void, mem::size_of, ptr};

use web0_plugin_sys as sys;

use super::{WindowId, window::WindowState};
use crate::{
  entry,
  env::{Env, enter_call, host_table},
  error::{HostError, JsError},
};

/// What happened to a window.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WindowEventKind {
  /// The window moved.
  Moved,
  /// The window was resized.
  Resized,
  /// The window took the focus.
  Focused,
  /// The window lost the focus.
  Blurred,
  /// The window closed.
  Closed,
  /// The window was shown.
  Shown,
  /// The window was hidden.
  Hidden,
  /// The first document of the window finished loading (1303).
  Ready,
  /// The window was asked to close; a subscriber of a builtin module may
  /// prevent it.
  Close,
  /// The text of the title bar changed.
  Title,
  /// The page of the window stopped answering.
  Unresponsive,
}

abi_li!(
  /// The kind, as the ABI names it in the mask of `window_on`.
  WindowEventKind,
  sys::EventKind,
  [
    sys::EVENT_MOVED => Moved,
    sys::EVENT_RESIZED => Resized,
    sys::EVENT_FOCUSED => Focused,
    sys::EVENT_BLURRED => Blurred,
    sys::EVENT_CLOSED => Closed,
    sys::EVENT_SHOWN => Shown,
    sys::EVENT_HIDDEN => Hidden,
    sys::EVENT_READY => Ready,
    sys::EVENT_CLOSE => Close,
    sys::EVENT_TITLE => Title,
    sys::EVENT_UNRESPONSIVE => Unresponsive,
  ]
);

/// One event of a window, on the thread of the context that subscribed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct WindowEvent {
  /// What happened.
  pub kind: WindowEventKind,
  /// The window it happened to.
  pub window_id: WindowId,
  /// The generation of the window, which tells it from one that took its id.
  pub generation: u32,
  /// The state of the window at the moment of the event.
  pub state: WindowState,
}

impl WindowEvent {
  fn of(raw: &sys::Event) -> Self {
    Self {
      kind: WindowEventKind::of(raw.kind).unwrap_or(WindowEventKind::Moved),
      window_id: WindowId::from_raw(raw.window_id),
      generation: raw.generation,
      state: WindowState::of(&raw.state),
    }
  }
}

/// The id of a subscription to the events of a window, 0 for none.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Subscription(pub u64);

impl<'scope> Env<'scope> {
  pub(super) fn subscribe<F>(
    &self,
    id: WindowId,
    kind_mask: u32,
    cb: F,
  ) -> Result<Subscription, JsError>
  where
    F: FnMut(&WindowEvent) + 'static,
  {
    let window_op = host_table()
      .and_then(|host| host.window_op)
      .ok_or_else(|| JsError::from(HostError::abi()))?;
    let data = Box::into_raw(Box::new(cb));
    let mut subscription: u64 = 0;
    let mut token: sys::CallToken = 0;
    let op = sys::WindowOp {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::WindowOp>() as u32,
      kind: sys::WIN_ON,
      window_id: id.to_raw(),
      u: sys::WindowOpU {
        on: sys::WindowOn {
          kind_mask,
          cb: Some(event_cb::<F>),
          data: data.cast::<c_void>(),
          drop: Some(event_drop::<F>),
          out_subscription: &mut subscription,
        },
      },
    };
    // SAFETY: the env is the one of the call, the op and the callback block
    // live for it, and the token is local.
    let status = unsafe { window_op(self.raw(), &op, ptr::null(), &mut token) };
    if let Err(error) = HostError::of_status(status) {
      // The host did not take the callback block: it is the one of the plugin
      // still.
      // SAFETY: the block came from `Box::into_raw` just above.
      drop(unsafe { Box::from_raw(data) });
      return Err(JsError::from(error));
    }
    Ok(Subscription(subscription))
  }

  pub(super) fn unsubscribe(&self, subscription: Subscription) -> Result<(), JsError> {
    if subscription.0 == 0 {
      return Ok(());
    }
    let window_op = host_table()
      .and_then(|host| host.window_op)
      .ok_or_else(|| JsError::from(HostError::abi()))?;
    let op = sys::WindowOp {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::WindowOp>() as u32,
      kind: sys::WIN_OFF,
      window_id: 0,
      u: sys::WindowOpU {
        subscription: subscription.0,
      },
    };
    let mut token: sys::CallToken = 0;
    // SAFETY: the env is the one of the call, the op lives for it, and the
    // token is local.
    let status = unsafe { window_op(self.raw(), &op, ptr::null(), &mut token) };
    HostError::of_status(status).map_err(JsError::from)
  }
}

/// The callback of a subscription: it runs on the thread of the context, in
/// the scope of its env, and a panic of the closure is caught here.
unsafe extern "C" fn event_cb<F>(
  raw_env: *mut sys::Env,
  data: *mut c_void,
  event: *const sys::Event,
) where
  F: FnMut(&WindowEvent),
{
  if data.is_null() || event.is_null() {
    return;
  }
  // SAFETY: the host calls the callback with the block of `subscribe`, on the
  // thread of the context.
  let cb = unsafe { &mut *data.cast::<F>() };
  // A handle the callback drops finds the env of the call under way.
  let _call = enter_call(raw_env);
  // SAFETY: the event is the one the host passed, and it lives for the call.
  let event = WindowEvent::of(unsafe { &*event });
  let _ = entry::guarded(|| cb(&event));
}

/// Frees the block of a subscription, once: when the plugin stops it, when the
/// window closes, or when the context goes.
unsafe extern "C" fn event_drop<F>(data: *mut c_void) {
  if data.is_null() {
    return;
  }
  // SAFETY: the host drops the block of `subscribe` once, and it came from
  // `Box::into_raw`.
  let _ = entry::guarded(|| drop(unsafe { Box::from_raw(data.cast::<F>()) }));
}
