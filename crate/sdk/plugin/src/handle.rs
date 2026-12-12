//! The handles of a plugin: the values it gives to JS as opaque resources, the
//! borrows of them inside one call, and the values of JS it keeps across calls.

use core::{
  cell::Cell,
  ffi::c_void,
  marker::PhantomData,
  mem::ManuallyDrop,
  ops::{Deref, DerefMut},
  ptr,
};

use web0_plugin_sys as sys;

use crate::{
  convert::{FromJs, JsType, ToJs},
  env::{Env, Value, call_env, host_table, value_slot},
  error::JsError,
};

/// A type whose value the plugin hands to JS, which drops it at the end of the
/// life of the wrapper, or when the context goes away.
///
/// The value lives on the heap of the plugin, and V8 only holds the pointer: no
/// state crosses the boundary as bytes, and the plugin writes no `unsafe impl
/// Send`. A type annotates itself with `#[web0_plugin::resource]`, which gives
/// the descriptor and the drop function.
pub trait Resource: Sized {
  /// The descriptor of the type: the address of its static names the type in
  /// the process, and its drop frees a value of it.
  const DESC: &'static sys::ObjDesc;
  /// The type as an error message names it.
  const TYPE_NAME: &'static str;

  /// The bytes the value holds outside the heap of Rust, as a window, a file or
  /// a connection does. V8 counts them as external memory and collects the
  /// wrappers that carry them sooner.
  fn external_size(&self) -> usize {
    0
  }
}

/// A value of the plugin JS owns: the host makes the wrapper object when the
/// value crosses, and V8 drops the value once the last reference of the object
/// goes.
///
/// A function answers with `Own::new(value)` and the host makes the wrapper on
/// the way out: the value names no handle of the context in between. A function
/// that attaches the callbacks of the value to it calls [`Env::own`] earlier in
/// the call, which keeps a handle: [`Own::value`] asks for the wrapper of the
/// call it runs in.
pub struct Own<T: Resource> {
  // The box, until the host takes it.
  ptr: Cell<*mut T>,
  // The wrapper object, as a handle of the context, 0 while the host holds none.
  handle: Cell<sys::Handle>,
  _marker: PhantomData<*mut T>,
}

impl<T: Resource> Own<T> {
  /// A value the plugin gives to JS.
  #[must_use]
  pub fn new(value: T) -> Self {
    Self {
      ptr: Cell::new(Box::into_raw(Box::new(value))),
      handle: Cell::new(0),
      _marker: PhantomData,
    }
  }

  pub(crate) fn from_handle(handle: sys::Handle) -> Self {
    Self {
      ptr: Cell::new(ptr::null_mut()),
      handle: Cell::new(handle),
      _marker: PhantomData,
    }
  }

  /// The wrapper object, as a value of this call. A value of [`Env::own`] names
  /// it; one of [`Own::new`] makes it when it crosses, so it holds none here.
  pub fn value<'scope>(&self, env: &Env<'scope>) -> Result<Value<'scope>, JsError> {
    let handle = self.handle.get();
    if handle == 0 {
      return Err(JsError::error("the value holds no wrapper yet"));
    }
    env
      .kept(handle, /* weak= */ false)?
      .ok_or_else(|| JsError::error("the handle is closed"))
  }
}

impl<T: Resource> Drop for Own<T> {
  fn drop(&mut self) {
    let ptr = self.ptr.replace(ptr::null_mut());
    if !ptr.is_null() {
      // The host never took the value: it is the one of the plugin still.
      // SAFETY: the box came from `Box::into_raw`, and no one else holds it.
      unsafe { drop(Box::from_raw(ptr)) };
    }
    let handle = self.handle.replace(0);
    if handle != 0 {
      let _ = release_handle(handle, /* weak= */ false);
    }
  }
}

impl<T: Resource> JsType for Own<T> {
  const TAG: sys::Tag = sys::TAG_VALUE;
  const NAME: &'static str = T::TYPE_NAME;
}

impl<T: Resource> ToJs for Own<T> {
  unsafe fn to_slot(&self, env: &Env<'_>) -> Result<sys::Slot, JsError> {
    if let handle @ 1.. = self.handle.get() {
      let word = env
        .kept(handle, /* weak= */ false)?
        .ok_or_else(|| JsError::error("the handle is closed"))?;
      return Ok(sys::Slot {
        tag: sys::TAG_VALUE,
        u: sys::SlotU { val: word.word() },
      });
    }
    let ptr = self.ptr.replace(ptr::null_mut());
    if ptr.is_null() {
      return Err(JsError::error("the value went over already"));
    }
    // SAFETY: the box is the one of the plugin, and the borrow only reads the
    // bytes the type reports.
    let bytes = unsafe { (&*ptr).external_size() };
    // A value that reports more bytes than a resource may is a bug of the plugin:
    // the host refuses it, and the value is the one of the plugin still.
    if bytes > sys::MAX_EXTERNAL_BYTES {
      self.ptr.set(ptr);
      return Err(JsError::error("the resource reports too many bytes"));
    }
    // SAFETY: the env is the one of the call.
    match unsafe { env.own_new::<T>(ptr, bytes) } {
      // The wrapper is a value of this call: the slot carries it as it came,
      // and no handle of the context outlives it. `Env::own` keeps a handle for
      // a value the call reads again.
      Ok(word) => Ok(value_slot(word)),
      Err(error) => {
        // The host did not take the box: the value is the one of the plugin.
        self.ptr.set(ptr);
        Err(error)
      }
    }
  }
}

/// A value of the plugin a function takes back: the wrapper object of JS is
/// closed, and the value belongs to Rust again, which drops it at the end of its
/// scope. A window or a connection therefore goes back to the system at once,
/// not at the next collection.
pub struct Take<T: Resource> {
  ptr: *mut T,
  _marker: PhantomData<*mut T>,
}

impl<T: Resource> Take<T> {
  /// The value itself.
  #[must_use]
  pub fn into_inner(self) -> T {
    let this = ManuallyDrop::new(self);
    // SAFETY: the pointer came from a box of this type, which no one else holds.
    unsafe { *Box::from_raw(this.ptr) }
  }
}

impl<T: Resource> Drop for Take<T> {
  fn drop(&mut self) {
    if !self.ptr.is_null() {
      // SAFETY: the pointer came from a box of this type, which no one else
      // holds.
      unsafe { drop(Box::from_raw(self.ptr)) };
    }
  }
}

impl<T: Resource> Deref for Take<T> {
  type Target = T;

  fn deref(&self) -> &T {
    // SAFETY: the borrow lives for the call, and the plugin holds the value.
    unsafe { &*self.ptr }
  }
}

impl<T: Resource> DerefMut for Take<T> {
  fn deref_mut(&mut self) -> &mut T {
    // SAFETY: the value is the one of the plugin, and no other borrow of it is
    // alive.
    unsafe { &mut *self.ptr }
  }
}

impl<T: Resource> JsType for Take<T> {
  const TAG: sys::Tag = sys::TAG_RES;
  const NAME: &'static str = T::TYPE_NAME;
}

impl<'scope, T: Resource> FromJs<'scope> for Take<T> {
  unsafe fn from_slot(env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    if slot.tag != Self::TAG {
      return Err(JsError::type_error(format!(
        "wants {}, got another value",
        Self::NAME
      )));
    }
    // SAFETY: the slot is one the host filled for this call.
    let ptr = env.take_slot::<T>(slot)?;
    Ok(Self {
      ptr: ptr.cast::<T>(),
      _marker: PhantomData,
    })
  }
}

/// A shared borrow of a resource of the plugin for one call. The host counted it
/// when the call started and gives it back when the call ends, so a borrow can
/// never leave the call.
pub struct Ref<'scope, T: Resource> {
  ptr: *const T,
  // The wrapper of the value as the word of the call that lent it: the borrow
  // lives inside that call, and no handle of the context is made for it.
  wrapper: Value<'scope>,
  _scope: PhantomData<&'scope T>,
}

impl<'scope, T: Resource> Ref<'scope, T> {
  pub(crate) const fn new(ptr: *mut c_void, wrapper: Value<'scope>) -> Self {
    Self {
      ptr: ptr.cast::<T>(),
      wrapper,
      _scope: PhantomData,
    }
  }

  /// The wrapper object of the value, as a value of this call: the private slots
  /// of it are the ones the call reads and writes.
  pub const fn value(&self) -> Value<'scope> {
    self.wrapper
  }
}

impl<T: Resource> Deref for Ref<'_, T> {
  type Target = T;

  fn deref(&self) -> &T {
    // SAFETY: the host lent the value for the call, and only shared borrows of
    // it are alive.
    unsafe { &*self.ptr }
  }
}

impl<T: Resource> JsType for Ref<'_, T> {
  const TAG: sys::Tag = sys::TAG_RES;
  const NAME: &'static str = T::TYPE_NAME;
}

/// The only borrow of a resource of the plugin for one call: a reentry that would
/// take the value again is refused with a TypeError, not two aliases of it.
pub struct RefMut<'scope, T: Resource> {
  ptr: *mut T,
  // The wrapper of the value as the word of the call that lent it: the borrow
  // lives inside that call, and no handle of the context is made for it.
  wrapper: Value<'scope>,
  _scope: PhantomData<&'scope mut T>,
}

impl<'scope, T: Resource> RefMut<'scope, T> {
  pub(crate) const fn new(ptr: *mut c_void, wrapper: Value<'scope>) -> Self {
    Self {
      ptr: ptr.cast::<T>(),
      wrapper,
      _scope: PhantomData,
    }
  }

  /// The wrapper object of the value, as a value of this call: the private slots
  /// of it are the ones the call reads and writes.
  pub const fn value(&self) -> Value<'scope> {
    self.wrapper
  }
}

impl<T: Resource> Deref for RefMut<'_, T> {
  type Target = T;

  fn deref(&self) -> &T {
    // SAFETY: the host lent the value for the call.
    unsafe { &*self.ptr }
  }
}

impl<T: Resource> DerefMut for RefMut<'_, T> {
  fn deref_mut(&mut self) -> &mut T {
    // SAFETY: the borrow is the only one of the value for the call.
    unsafe { &mut *self.ptr }
  }
}

impl<T: Resource> JsType for RefMut<'_, T> {
  const TAG: sys::Tag = sys::TAG_RES;
  const NAME: &'static str = T::TYPE_NAME;
}

/// A value of JS the plugin keeps across calls. It is no `Send`: the value lives
/// in the context of its thread, and a handle of another thread would be no
/// handle at all.
pub struct Js<T: ?Sized> {
  handle: sys::Handle,
  _marker: PhantomData<*mut T>,
}

impl<T: ?Sized> Js<T> {
  pub(crate) const fn from_handle(handle: sys::Handle) -> Self {
    Self {
      handle,
      _marker: PhantomData,
    }
  }

  /// The value, for this call.
  pub fn value<'scope>(&self, env: &Env<'scope>) -> Result<Value<'scope>, JsError> {
    env
      .kept(self.handle, /* weak= */ false)?
      .ok_or_else(|| JsError::error("the handle is closed"))
  }
}

impl<T: ?Sized> Drop for Js<T> {
  fn drop(&mut self) {
    let _ = release_handle(self.handle, /* weak= */ false);
  }
}

/// A value of JS the plugin observes across calls: the handle does not keep the
/// value, which V8 may collect while the plugin holds it.
pub struct WeakJs<T: ?Sized> {
  handle: sys::Handle,
  _marker: PhantomData<*mut T>,
}

impl<T: ?Sized> WeakJs<T> {
  pub(crate) const fn from_handle(handle: sys::Handle) -> Self {
    Self {
      handle,
      _marker: PhantomData,
    }
  }

  /// The value, for this call, `None` once V8 collected it.
  pub fn value<'scope>(&self, env: &Env<'scope>) -> Result<Option<Value<'scope>>, JsError> {
    env.kept(self.handle, /* weak= */ true)
  }
}

impl<T: ?Sized> Drop for WeakJs<T> {
  fn drop(&mut self) {
    let _ = release_handle(self.handle, /* weak= */ true);
  }
}

/// A JS function the plugin made of one of its closures. The function keeps the
/// closure alive, and the host drops it once JS has no function left, or when the
/// context goes away.
pub struct JsFn {
  // The function, as a handle of the context: a value kept in a slot of the plugin
  // names it in any call of the context.
  handle: sys::Handle,
  // A function lives in the context of its thread, which no other thread has.
  _marker: PhantomData<*mut ()>,
}

impl JsFn {
  pub(crate) const fn from_handle(handle: sys::Handle) -> Self {
    Self {
      handle,
      _marker: PhantomData,
    }
  }
}

impl Drop for JsFn {
  fn drop(&mut self) {
    let _ = release_handle(self.handle, /* weak= */ false);
  }
}

impl JsType for JsFn {
  const TAG: sys::Tag = sys::TAG_VALUE;
  const NAME: &'static str = "function";
}

impl ToJs for JsFn {
  unsafe fn to_slot(&self, env: &Env<'_>) -> Result<sys::Slot, JsError> {
    let word = env
      .kept(self.handle, /* weak= */ false)?
      .ok_or_else(|| JsError::error("the handle is closed"))?;
    Ok(sys::Slot {
      tag: sys::TAG_VALUE,
      u: sys::SlotU { val: word.word() },
    })
  }
}

/// Lets a handle go, with the env of the call under way. A handle dropped outside
/// a call is left to the end of the context, which lets every slot go anyway:
/// the table of a context that is gone holds nothing.
fn release_handle(handle: sys::Handle, weak: bool) -> Option<()> {
  let raw = call_env()?;
  let host = host_table()?;
  let drop = if weak { host.drop_weak } else { host.drop_keep };
  // SAFETY: the env is the one of the call under way, of the context that made
  // the handle.
  unsafe { drop?(raw, handle) };
  Some(())
}
