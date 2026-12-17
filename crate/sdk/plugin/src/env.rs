//! The env of one call, the values that cross it, and the arguments of a call.

use core::{
  cell::Cell,
  ffi::{c_char, c_void},
  marker::PhantomData,
  mem::size_of,
  ptr,
};
use std::sync::{
  OnceLock,
  atomic::{AtomicPtr, Ordering},
};

use web0_plugin_sys as sys;

use crate::{
  buffer::{Live, PinnedBuf},
  convert::{FromJs, JsType, ToJs},
  entry,
  error::JsError,
  function::{CallArgs, JsChannel, JsFunction, call, channel},
  handle::{Js, JsFn, Own, Ref, RefMut, Resource, WeakJs},
};

// The table of the host, written once by the `web0_plugin_main` of the plugin,
// as the ABI carries it: `swap_host` reads it to hand the old table back.
static HOST: AtomicPtr<sys::Host> = AtomicPtr::new(ptr::null_mut());

// The entries of the table, without the option: `set_host` checked the table
// of the ABI once, and every call of the SDK reads an entry and calls it.
static FNS: AtomicPtr<HostFns> = AtomicPtr::new(ptr::null_mut());

/// The table of the host, with every entry of the ABI behind it. [`set_host`]
/// checked the table it came from, so no call of the SDK checks an entry
/// again.
pub(crate) struct HostFns {
  pub(crate) add_fn: sys::AddFn,
  pub(crate) add_obj: sys::AddObj,
  pub(crate) key_intern: sys::KeyIntern,
  pub(crate) obj_new: sys::ObjNew,
  pub(crate) obj_get: sys::ObjGet,
  pub(crate) obj_set: sys::ObjSet,
  pub(crate) arr_new: sys::ArrNew,
  pub(crate) arr_get: sys::ArrGet,
  pub(crate) arr_set: sys::ArrSet,
  pub(crate) arr_get_batch: sys::ArrGetBatch,
  pub(crate) arr_set_batch: sys::ArrSetBatch,
  pub(crate) throw_error: sys::ThrowError,
  pub(crate) own_new: sys::OwnNew,
  pub(crate) own_take: sys::OwnTake,
  pub(crate) borrow: sys::Borrow,
  pub(crate) attach: sys::Attach,
  pub(crate) attached: sys::Attached,
  pub(crate) keep: sys::Keep,
  pub(crate) kept: sys::Kept,
  pub(crate) drop_keep: sys::DropKeep,
  pub(crate) weak_ref: sys::WeakRef,
  pub(crate) weak_get: sys::WeakGet,
  pub(crate) drop_weak: sys::DropWeak,
  pub(crate) create_fn: sys::CreateFn,
  pub(crate) buf_alloc: sys::BufAlloc,
  pub(crate) buf_commit: sys::BufCommit,
  pub(crate) buf_abort: sys::BufAbort,
  pub(crate) buf_new: sys::BufNew,
  pub(crate) buf_pin: sys::BufPinFn,
  pub(crate) buf_unpin: sys::BufUnpinFn,
  pub(crate) buf_live: sys::BufLiveFn,
  pub(crate) buf_live_release: sys::BufLiveReleaseFn,
  pub(crate) spawn_blocking: sys::SpawnBlocking,
  // The entries of the `host` half: with the feature off the crate
  // compiles no window, no call of the UI thread and no keep-alive, and a
  // field nothing reads is a warning of the build of a plugin (2508).
  #[cfg(feature = "host")]
  pub(crate) caller_get: sys::CallerGet,
  #[cfg(feature = "host")]
  pub(crate) window_cap: sys::WindowCap,
  #[cfg(feature = "host")]
  pub(crate) window_op: sys::WindowOpFn,
  #[cfg(feature = "host")]
  pub(crate) ui_post: sys::UiPost,
  #[cfg(feature = "host")]
  pub(crate) call_take: sys::CallTake,
  #[cfg(feature = "host")]
  pub(crate) call_cancel: sys::CallCancel,
  pub(crate) value_call: sys::ValueCall,
  pub(crate) channel_new: sys::ChannelNew,
  pub(crate) channel_call: sys::ChannelCall,
  pub(crate) channel_emit: sys::ChannelEmit,
  pub(crate) channel_drop: sys::ChannelDrop,
  pub(crate) add_method: sys::AddMethod,
  pub(crate) fast_env_of: sys::FastEnvOf,
  #[cfg(feature = "host")]
  pub(crate) keep_alive_add: sys::KeepAliveAdd,
  #[cfg(feature = "host")]
  pub(crate) keep_alive_release: sys::KeepAliveRelease,
}

impl HostFns {
  /// The entries of `host`, where the table is the one of this ABI and every
  /// entry is there. The check and the extraction are the one function, and a
  /// field the table lacks is the one `None` of it: no caller of this can
  /// reach a missing entry.
  fn normalized(host: &sys::Host) -> Option<Self> {
    if sys::host_check(host) != sys::OK {
      return None;
    }
    Some(Self {
      add_fn: host.add_fn?,
      add_obj: host.add_obj?,
      key_intern: host.key_intern?,
      obj_new: host.obj_new?,
      obj_get: host.obj_get?,
      obj_set: host.obj_set?,
      arr_new: host.arr_new?,
      arr_get: host.arr_get?,
      arr_set: host.arr_set?,
      arr_get_batch: host.arr_get_batch?,
      arr_set_batch: host.arr_set_batch?,
      throw_error: host.throw_error?,
      own_new: host.own_new?,
      own_take: host.own_take?,
      borrow: host.borrow?,
      attach: host.attach?,
      attached: host.attached?,
      keep: host.keep?,
      kept: host.kept?,
      drop_keep: host.drop_keep?,
      weak_ref: host.weak_ref?,
      weak_get: host.weak_get?,
      drop_weak: host.drop_weak?,
      create_fn: host.create_fn?,
      buf_alloc: host.buf_alloc?,
      buf_commit: host.buf_commit?,
      buf_abort: host.buf_abort?,
      buf_new: host.buf_new?,
      buf_pin: host.buf_pin?,
      buf_unpin: host.buf_unpin?,
      buf_live: host.buf_live?,
      buf_live_release: host.buf_live_release?,
      spawn_blocking: host.spawn_blocking?,
      #[cfg(feature = "host")]
      caller_get: host.caller_get?,
      #[cfg(feature = "host")]
      window_cap: host.window_cap?,
      #[cfg(feature = "host")]
      window_op: host.window_op?,
      #[cfg(feature = "host")]
      ui_post: host.ui_post?,
      #[cfg(feature = "host")]
      call_take: host.call_take?,
      #[cfg(feature = "host")]
      call_cancel: host.call_cancel?,
      value_call: host.value_call?,
      channel_new: host.channel_new?,
      channel_call: host.channel_call?,
      channel_emit: host.channel_emit?,
      channel_drop: host.channel_drop?,
      add_method: host.add_method?,
      fast_env_of: host.fast_env_of?,
      #[cfg(feature = "host")]
      keep_alive_add: host.keep_alive_add?,
      #[cfg(feature = "host")]
      keep_alive_release: host.keep_alive_release?,
    })
  }
}

thread_local! {
  // The env of the call under way, for the drop of a handle: a handle lets go
  // of its slot while the context is there, and the entry that made it is the
  // one that can say so.
  static CALL_ENV: Cell<*mut sys::Env> =
    const { Cell::new(ptr::null_mut()) };
}

/// Checks the table of the host, and normalizes its entries into the static:
/// the first table wins, one host loads a plugin once in the process. A table
/// of another ABI, or one with an entry missing, installs nothing.
///
/// # Safety
///
/// `host` is the table the host handed to `web0_plugin_main`, and it outlives
/// every call into the plugin.
#[doc(hidden)]
pub unsafe fn set_host(host: *const sys::Host) -> bool {
  let Some(table) = (unsafe { host.as_ref() }).and_then(HostFns::normalized) else {
    return false;
  };
  let table = Box::into_raw(Box::new(table));
  if HOST
    .compare_exchange(
      ptr::null_mut(),
      host.cast_mut(),
      Ordering::AcqRel,
      Ordering::Acquire,
    )
    .is_err()
  {
    // Another host is in: the copy of the entries of this one is not the
    // table of the process, and no reader saw it.
    // SAFETY: the copy came out of the box just above.
    unsafe { drop(Box::from_raw(table)) };
    return false;
  }
  FNS.store(table, Ordering::Release);
  true
}

/// Replaces the table of the host and answers the one that was there, for a
/// test that runs a table of another version. A plugin never calls it. A
/// table that fails the check clears the entries, and every call of the SDK
/// refuses until a table that passes is in.
///
/// # Safety
///
/// The same as [`set_host`], and no call of the plugin is under way: the
/// table the other threads read is the one that is put back.
#[doc(hidden)]
pub unsafe fn swap_host(host: *const sys::Host) -> *const sys::Host {
  let old = HOST.swap(host.cast_mut(), Ordering::AcqRel).cast_const();
  match (unsafe { host.as_ref() }).and_then(HostFns::normalized) {
    // The entries of the table that went out live as long as it does.
    Some(table) => FNS.store(Box::into_raw(Box::new(table)), Ordering::Release),
    None => FNS.store(ptr::null_mut(), Ordering::Release),
  }
  old
}

/// The entries of the host, where one was set. The static is empty where no
/// host was set, or where the table a test put in failed the check: every
/// entry of the SDK fails closed on it.
pub(crate) fn host_table() -> Option<&'static HostFns> {
  let table = FNS.load(Ordering::Acquire);
  // SAFETY: `set_host` normalized the table it stored, and it lives for the
  // process, as the table of the host does.
  (!table.is_null()).then(|| unsafe { &*table })
}

/// The env of the call under way on this thread, where one is.
///
/// A handle of a value of JS lets its slot go with it, and only the call under
/// way knows the env. A handle dropped outside a call is left to the end of the
/// context, which lets every slot go anyway.
pub(crate) fn call_env() -> Option<*mut sys::Env> {
  let env = CALL_ENV.with(|env| env.get());
  (!env.is_null()).then_some(env)
}

/// Enters a call: the env of the call under way, taken back when the frame
/// ends. A call nested in another one puts the env of the outer call back.
pub(crate) struct CallFrame {
  outer: *mut sys::Env,
}

impl Drop for CallFrame {
  fn drop(&mut self) {
    CALL_ENV.with(|env| env.set(self.outer));
  }
}

/// Marks the start of a call on the thread.
pub(crate) fn enter_call(raw: *mut sys::Env) -> CallFrame {
  let outer = CALL_ENV.with(|env| env.replace(raw));
  CallFrame { outer }
}

/// A slot that holds nothing.
pub(crate) const fn none_slot() -> sys::Slot {
  sys::Slot {
    tag: sys::TAG_NONE,
    u: sys::SlotU { u64: 0 },
  }
}

/// The slot of a value of the call.
pub(crate) const fn value_slot(word: sys::Value) -> sys::Slot {
  sys::Slot {
    tag: sys::TAG_VALUE,
    u: sys::SlotU { val: word },
  }
}

/// The context of one call on the thread of its JS context. It can only come
/// from an entry, so a borrow it hands out cannot leave the call.
#[derive(Clone, Copy)]
pub struct Env<'scope> {
  raw: *mut sys::Env,
  host: &'static HostFns,
  _scope: PhantomData<&'scope ()>,
}

impl<'scope> Env<'scope> {
  /// The env of a call, from the raw handle of the ABI.
  ///
  /// # Safety
  ///
  /// `raw` is the env the host passes to the entry, `host` is the table of the
  /// host, and the env lives until the entry returns.
  pub(crate) unsafe fn from_raw(raw: *mut sys::Env, host: &'static HostFns) -> Self {
    Self {
      raw,
      host,
      _scope: PhantomData,
    }
  }

  /// The id of a property name, the same for the same text in the process.
  pub fn key(&self, text: &str) -> u32 {
    // SAFETY: the text is UTF-8 with a length, and it lives for the call.
    unsafe { (self.host.key_intern)(self.raw, text.as_ptr().cast::<c_char>(), text.len()) }
  }

  /// The id of `text`, kept in `cell` once the host answers one. A failed
  /// interning answers 0 and is not kept, so the next call asks again.
  pub fn key_cached(&self, cell: &OnceLock<u32>, text: &str) -> u32 {
    if let Some(key) = cell.get() {
      return *key;
    }
    let key = self.key(text);
    if key != 0 {
      let _ = cell.set(key);
    }
    key
  }

  /// An empty JS object.
  pub fn new_object(&self) -> Value<'scope> {
    // SAFETY: the env is the one of the call.
    Value::from_word(unsafe { (self.host.obj_new)(self.raw) })
  }

  /// A JS array of `len` empty elements.
  pub fn new_array(&self, len: u32) -> Value<'scope> {
    // SAFETY: the env is the one of the call.
    Value::from_word(unsafe { (self.host.arr_new)(self.raw, len) })
  }

  /// The property `key` of `obj` as `T`. `label` names the field in the message
  /// of a missing value: `the field "x"`.
  pub fn get<T: FromJs<'scope>>(
    &self,
    obj: Value<'scope>,
    key: u32,
    label: &str,
  ) -> Result<T, JsError> {
    let mut slot = none_slot();
    // SAFETY: the value and the key are of this call, and the slot is local.
    let status = unsafe { (self.host.obj_get)(self.raw, obj.word, key, T::TAG, &mut slot) };
    match status {
      sys::OK => {
        if slot.tag == sys::TAG_NONE && !T::ALLOWS_MISSING {
          return Err(JsError::type_error(format!("{label} is missing")));
        }
        // SAFETY: the host filled the slot for this call.
        unsafe { T::from_slot(self, &slot) }
      }
      sys::THROW => Err(JsError::pending()),
      // A host of this ABI says why on its own; one that only refuses leaves
      // the expected shape to the message here.
      _ => Err(JsError::type_error(format!("{label} wants object"))),
    }
  }

  /// Writes `value` to the property `key` of `obj`.
  pub fn set<T: ToJs>(&self, obj: Value<'scope>, key: u32, value: &T) -> Result<(), JsError> {
    // SAFETY: the env is the one of the call.
    let slot = unsafe { value.to_slot(self) }?;
    // SAFETY: the value and the key are of this call, and the slot is local.
    match unsafe { (self.host.obj_set)(self.raw, obj.word, key, &slot) } {
      sys::OK => Ok(()),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the host cannot write the property")),
    }
  }

  /// Element `at` of `arr` as `T`. `label` names the element in the message of
  /// a missing one.
  pub fn at<T: FromJs<'scope>>(
    &self,
    arr: Value<'scope>,
    at: u32,
    label: &str,
  ) -> Result<T, JsError> {
    match self.try_at::<T>(arr, at)? {
      Some(value) => Ok(value),
      // SAFETY: an empty slot the host answered for this call.
      None if T::ALLOWS_MISSING => unsafe { T::from_slot(self, &none_slot()) },
      None => Err(JsError::type_error(format!("{label} is missing"))),
    }
  }

  /// Element `at` of `arr` as `T`, `None` past the end and on null.
  pub(crate) fn try_at<T: FromJs<'scope>>(
    &self,
    arr: Value<'scope>,
    at: u32,
  ) -> Result<Option<T>, JsError> {
    let mut slot = none_slot();
    // SAFETY: the value is of this call, and the slot is local.
    match unsafe { (self.host.arr_get)(self.raw, arr.word, at, T::TAG, &mut slot) } {
      sys::OK => {
        if slot.tag == sys::TAG_NONE {
          return Ok(None);
        }
        // SAFETY: the host filled the slot for this call.
        unsafe { T::from_slot(self, &slot) }.map(Some)
      }
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::type_error("the element wants array")),
    }
  }

  /// Writes `value` to element `at` of `arr`.
  pub fn put<T: ToJs>(&self, arr: Value<'scope>, at: u32, value: &T) -> Result<(), JsError> {
    // SAFETY: the env is the one of the call.
    let slot = unsafe { value.to_slot(self) }?;
    // SAFETY: the value is of this call, and the slot is local.
    match unsafe { (self.host.arr_set)(self.raw, arr.word, at, &slot) } {
      sys::OK => Ok(()),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the element cannot be written")),
    }
  }

  /// Reads `out.len()` elements of `arr` from `at` as `T` in one call of the
  /// host.
  pub(crate) fn at_batch<T: JsType>(
    &self,
    arr: Value<'scope>,
    at: u32,
    out: &mut [sys::Slot],
  ) -> Result<(), JsError> {
    let len = u32::try_from(out.len()).map_err(|_| JsError::type_error("the array is too long"))?;
    // SAFETY: the value is of this call, and the slots are local.
    match unsafe {
      (self.host.arr_get_batch)(self.raw, arr.word, at, T::TAG, out.as_mut_ptr(), len)
    } {
      sys::OK => Ok(()),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::type_error("the element wants array")),
    }
  }

  /// Writes `slot_li` to the elements of `arr` from `at` in one call of the
  /// host.
  pub(crate) fn put_batch(
    &self,
    arr: Value<'scope>,
    at: u32,
    slot_li: &[sys::Slot],
  ) -> Result<(), JsError> {
    let len =
      u32::try_from(slot_li.len()).map_err(|_| JsError::type_error("the array is too long"))?;
    // SAFETY: the value and the slots are of this call.
    match unsafe { (self.host.arr_set_batch)(self.raw, arr.word, at, slot_li.as_ptr(), len) } {
      sys::OK => Ok(()),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the elements cannot be written")),
    }
  }

  /// Gives `value` to JS now: the wrapper object exists for the rest of the
  /// call, which a function that attaches the callbacks of the value to it needs
  /// before it answers. A function that only answers with the value writes
  /// `Own::new(value)` and the host makes the wrapper on the way out.
  pub fn own<T: Resource>(&self, value: T) -> Result<Own<T>, JsError> {
    let bytes = value.external_size();
    if bytes > sys::MAX_EXTERNAL_BYTES {
      return Err(JsError::error("the resource reports too many bytes"));
    }
    let boxed = Box::into_raw(Box::new(value));
    // SAFETY: the env is the one of the call, and the box goes to the host,
    // which drops it with the drop of the type once JS is done with it.
    match unsafe { self.own_new::<T>(boxed, bytes) } {
      // The call reads the wrapper again, so it keeps a handle of the context.
      Ok(word) => Ok(Own::from_handle(self.keep_word(word)?)),
      Err(error) => {
        // SAFETY: the host did not take the box, which came from `Box::into_raw`.
        unsafe { drop(Box::from_raw(boxed)) };
        Err(error)
      }
    }
  }

  /// The wrapper object of `box`, with `bytes` of external memory reported: the
  /// host owns the box on `OK`, and the plugin keeps it otherwise. `OK` is the
  /// ownership of the value, whatever the slot says.
  pub(crate) unsafe fn own_new<T: Resource>(
    &self,
    value: *mut T,
    bytes: usize,
  ) -> Result<sys::Value, JsError> {
    let mut slot = none_slot();
    // SAFETY: the env is the one of the call, and the caller hands the box over.
    let status = unsafe {
      (self.host.own_new)(
        self.raw,
        T::DESC.type_id,
        value.cast::<c_void>(),
        bytes,
        &mut slot,
      )
    };
    if status == sys::OK {
      // The host took the box: the value is no longer the one of the plugin, and
      // a slot that does not say where it is a bug of the host, not a value to
      // hand back.
      if slot.tag != sys::TAG_VALUE || unsafe { slot.u.val } == 0 {
        return Err(JsError::error(
          "the host took the value and named no wrapper",
        ));
      }
      // SAFETY: the tag says the union holds the word of a value of the call.
      return Ok(unsafe { slot.u.val });
    }
    match status {
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the host cannot hold a resource")),
    }
  }

  /// Keeps a value of the call, as the handle of the table of the context.
  pub(crate) fn keep_word(&self, word: sys::Value) -> Result<sys::Handle, JsError> {
    let slot = sys::Slot {
      tag: sys::TAG_VALUE,
      u: sys::SlotU { val: word },
    };
    self.keep_slot(&slot, /* weak= */ false)
  }

  /// The handle of a slot of the call, strong or weak.
  pub(crate) fn keep_slot(&self, slot: &sys::Slot, weak: bool) -> Result<sys::Handle, JsError> {
    let keep = if weak {
      self.host.weak_ref
    } else {
      self.host.keep
    };
    // SAFETY: the slot is of this call, and the host reads it before the call
    // ends.
    match unsafe { keep(self.raw, slot) } {
      0 => Err(JsError::error("the host cannot keep a value")),
      handle => Ok(handle),
    }
  }

  /// Keeps `value` across calls: the handle is good until it is dropped or the
  /// context goes away.
  pub fn keep<T: ToJs>(&self, value: &T) -> Result<Js<T>, JsError> {
    // SAFETY: the env is the one of the call.
    let slot = unsafe { value.to_slot(self) }?;
    Ok(Js::from_handle(self.keep_slot(&slot, /* weak= */ false)?))
  }

  /// Observes `value` across calls without keeping it: the handle is good until
  /// it is dropped, and reads a value that is gone once V8 collected it.
  pub fn weak_ref<T: ToJs>(&self, value: &T) -> Result<WeakJs<T>, JsError> {
    // SAFETY: the env is the one of the call.
    let slot = unsafe { value.to_slot(self) }?;
    Ok(WeakJs::from_handle(
      self.keep_slot(&slot, /* weak= */ true)?,
    ))
  }

  /// Writes `value` into the private slot `key` of `obj`: JS cannot enumerate,
  /// read or write it. A handle stores there the callbacks of its resource, so
  /// the cycle of the handle and the callbacks stays in the heap of V8.
  pub fn attach<T: ToJs>(&self, obj: Value<'scope>, key: u32, value: &T) -> Result<(), JsError> {
    // SAFETY: the env is the one of the call.
    let slot = unsafe { value.to_slot(self) }?;
    // SAFETY: the object and the slot are of this call.
    match unsafe { (self.host.attach)(self.raw, obj.word, key, &slot) } {
      sys::OK => Ok(()),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the object takes no private slot")),
    }
  }

  /// The private slot `key` of `obj`, where it holds one.
  pub fn attached<T: FromJs<'scope>>(
    &self,
    obj: Value<'scope>,
    key: u32,
    label: &str,
  ) -> Result<Option<T>, JsError> {
    let mut slot = none_slot();
    // SAFETY: the object is of this call, and the slot is local.
    match unsafe { (self.host.attached)(self.raw, obj.word, key, &mut slot) } {
      sys::OK => {
        if slot.tag == sys::TAG_NONE {
          return Ok(None);
        }
        // SAFETY: the host filled the slot for this call.
        unsafe { T::from_slot(self, &slot) }
          .map(Some)
          .map_err(|error| error.at(label))
      }
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the object takes no private slot")),
    }
  }

  /// Pins the bytes of `value` past the call: the host keeps the backing store
  /// of the buffer, and the [`PinnedBuf`] releases it on the thread of the
  /// context, or leaves it to the close of the context. JS must not write the
  /// buffer while the pin is held.
  pub fn pin(&self, value: Value<'scope>) -> Result<PinnedBuf, JsError> {
    // The pin outlives the call, so the value keeps the life of the context
    // along with it.
    let live = unsafe { self.live() }.ok_or_else(|| JsError::error("the context is gone"))?;
    let mut data: *const u8 = ptr::null();
    let mut len = 0usize;
    let mut pin = 0;
    // SAFETY: the value is of this call, and the slots are local.
    match unsafe { (self.host.buf_pin)(self.raw, value.word, &mut data, &mut len, &mut pin) } {
      sys::OK if pin != 0 => {
        // SAFETY: the host pinned the store of `data` for `len` bytes, and no
        // other value holds the pin.
        Ok(unsafe { PinnedBuf::new(data, len, pin, live, self.raw) })
      }
      sys::OK => Err(JsError::error("the host pinned no bytes")),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::type_error("wants buffer")),
    }
  }

  /// A reference to the life of the bytes of the context, for a value that
  /// outlives the call: the host marks it dead when the context closes.
  ///
  /// # Safety
  ///
  /// The env is the one of the call.
  pub(crate) unsafe fn live(&self) -> Option<Live> {
    let buf_live = self.host.buf_live;
    let release = self.host.buf_live_release;
    // SAFETY: the env is the one of the call, and the table of the host is the
    // one of its process.
    let raw = unsafe { buf_live(self.raw) };
    (!raw.is_null()).then(|| unsafe { Live::new(raw, release) })
  }

  /// The env as the host named it, for the drop of a value that outlived its
  /// call: it calls the host only on the context it came from.
  pub(crate) const fn raw(&self) -> *mut sys::Env {
    self.raw
  }

  /// An allocation of `len` bytes inside the sandbox of V8, uninitialized, and
  /// the token that names it until a commit or an abort.
  pub(crate) unsafe fn buf_alloc(&self, len: usize) -> Result<(u64, *mut u8), JsError> {
    let mut data: *mut u8 = ptr::null_mut();
    let mut token = 0;
    // SAFETY: the env is the one of the call, and the outputs are local.
    match unsafe { (self.host.buf_alloc)(self.raw, len, &mut data, &mut token) } {
      sys::OK if token != 0 => Ok((token, data)),
      sys::OK => Err(JsError::error(
        "the host allocated bytes and named no allocation",
      )),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the host cannot allocate bytes")),
    }
  }

  /// The allocation `token` as a `Uint8Array` of `len` bytes: the host owns the
  /// bytes when it answers OK.
  pub(crate) unsafe fn buf_commit(&self, token: u64, len: usize) -> Result<sys::Value, JsError> {
    let mut slot = none_slot();
    // SAFETY: the env is the one of the call, and the slot is local.
    match unsafe { (self.host.buf_commit)(self.raw, token, len, &mut slot) } {
      sys::OK if slot.tag == sys::TAG_VALUE && unsafe { slot.u.val } != 0 => {
        // SAFETY: the tag says the union holds the word of a value of the call.
        Ok(unsafe { slot.u.val })
      }
      sys::OK => Err(JsError::error("the host committed no value")),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the host cannot commit bytes")),
    }
  }

  /// A copy of `bytes` inside the sandbox of V8, as a `Uint8Array`: the host owns
  /// the bytes when it answers OK.
  pub(crate) unsafe fn buf_new(&self, bytes: &[u8]) -> Result<sys::Value, JsError> {
    let mut slot = none_slot();
    // SAFETY: the env is the one of the call, and the bytes live for it.
    match unsafe { (self.host.buf_new)(self.raw, bytes.as_ptr(), bytes.len(), &mut slot) } {
      sys::OK if slot.tag == sys::TAG_VALUE && unsafe { slot.u.val } != 0 => {
        // SAFETY: the tag says the union holds the word of a value of the call.
        Ok(unsafe { slot.u.val })
      }
      sys::OK => Err(JsError::error("the host took no bytes")),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the host cannot take bytes")),
    }
  }

  /// A JS function of `f`: the arguments of a call cross as values, and its
  /// answer is `T`. The closure goes once JS has no function left, or when the
  /// context does.
  pub fn create_function<F, T>(&self, f: F) -> Result<JsFn, JsError>
  where
    F: for<'a> Fn(Env<'a>, ArgLi<'a>) -> Result<T, JsError> + 'static,
    T: ToJs,
  {
    let data = Box::into_raw(Box::new(f));
    let desc = sys::ClosureDesc {
      abi_version: sys::ABI_VERSION,
      struct_size: size_of::<sys::ClosureDesc>() as u32,
      data: data.cast::<c_void>(),
      call: Some(closure_call::<F, T>),
      drop: Some(closure_drop::<F>),
    };
    let mut slot = none_slot();
    // SAFETY: the env is the one of the call, and the descriptor lives for the
    // call; the host reads it before it returns.
    let status = unsafe { (self.host.create_fn)(self.raw, &desc, &mut slot) };
    if status == sys::OK {
      // The host took the closure, whatever the slot says: a slot that does not
      // name the function is a bug of the host, and the closure is the one of the
      // context from now on.
      if slot.tag != sys::TAG_VALUE || unsafe { slot.u.val } == 0 {
        return Err(JsError::error(
          "the host took the closure and named no function",
        ));
      }
      // SAFETY: the tag says the union holds the word of a value of the call.
      return self.keep_word(unsafe { slot.u.val }).map(JsFn::from_handle);
    }
    // The function was not made: the closure is the one of the plugin still.
    // SAFETY: the box came from `Box::into_raw` above.
    unsafe { drop(Box::from_raw(data)) };
    match status {
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::error("the host cannot make a function")),
    }
  }

  /// The entries of the host this env was made with.
  pub(crate) const fn host(&self) -> &'static HostFns {
    self.host
  }

  /// Calls the function `f` of the page with `this` as its receiver and `args`,
  /// and reads the value as `R` (0308). `None` is `undefined` as the receiver.
  ///
  /// An exception of the call is a [`JsError`] that names it; the exception
  /// itself stays pending on the context, so an entry that answers the error
  /// throws it as it was.
  pub fn call<R, A>(
    &self,
    f: &JsFunction<'_>,
    this: Option<Value<'scope>>,
    args: A,
  ) -> Result<R, JsError>
  where
    R: FromJs<'scope>,
    A: CallArgs,
  {
    call(self, f, this, args)
  }

  /// Keeps the function `f` of the page across threads: the calls of the
  /// channel travel from any thread to the sequence of this context (0308).
  pub fn channel(&self, f: &JsFunction<'scope>) -> Result<JsChannel, JsError> {
    channel(self, f)
  }

  /// Throws `error` on the JS context of the call.
  pub(crate) fn throw(&self, error: &JsError) {
    let message = error.message().as_bytes();
    let class = error.class().unwrap_or("").as_bytes();
    let (code, has_code) = match error.code() {
      Some(code) => (code, 1),
      None => (0, 0),
    };
    // SAFETY: the text lives in the error for the call, and the env is the one
    // of the call.
    unsafe {
      (self.host.throw_error)(
        self.raw,
        error.kind().abi(),
        message.as_ptr().cast::<c_char>(),
        message.len(),
        class.as_ptr().cast::<c_char>(),
        class.len(),
        code,
        has_code,
      );
    }
  }

  /// The value of a handle the plugin keeps, `None` where a weak value is gone.
  pub(crate) fn kept(
    &self,
    handle: sys::Handle,
    weak: bool,
  ) -> Result<Option<Value<'scope>>, JsError> {
    let mut slot = none_slot();
    let status = if weak {
      // SAFETY: the env is the one of the call, and the slot is local.
      unsafe { (self.host.weak_get)(self.raw, handle, &mut slot) }
    } else {
      // SAFETY: the env is the one of the call, and the slot is local.
      unsafe { (self.host.kept)(self.raw, handle, &mut slot) }
    };
    match status {
      // SAFETY: the tag says the union holds the word of a value of the call.
      sys::OK => Ok(
        (slot.tag == sys::TAG_VALUE && unsafe { slot.u.val } != 0)
          .then(|| Value::from_word(unsafe { slot.u.val })),
      ),
      sys::THROW => Err(JsError::pending()),
      sys::ERR_CLOSED => Err(JsError::error("the handle is closed")),
      _ => Err(JsError::error("the host cannot read a value")),
    }
  }

  /// The box of a wrapper of `T` for the call, or the error that refused it.
  pub(crate) fn borrow_slot<T: Resource>(
    &self,
    slot: &sys::Slot,
    exclusive: bool,
  ) -> Result<*mut c_void, JsError> {
    // SAFETY: the union holds the word of a value only where the tag says so,
    // and the host fills a TAG_RES slot with it.
    let mut out: *mut c_void = ptr::null_mut();
    // SAFETY: the slot is of this call, and the box lives until the call ends,
    // which is the lifetime the borrow is given for.
    let status = unsafe {
      (self.host.borrow)(
        self.raw,
        slot.u.val,
        T::DESC.type_id,
        i32::from(exclusive),
        &mut out,
      )
    };
    match status {
      sys::OK if !out.is_null() => Ok(out),
      sys::OK => Err(JsError::type_error("the resource is closed")),
      sys::ERR_CLOSED => Err(JsError::type_error("the resource is closed")),
      sys::ERR_BORROW => Err(JsError::type_error("the resource is borrowed")),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::type_error(format!(
        "wants {}, got another resource",
        T::TYPE_NAME
      ))),
    }
  }

  /// The box of a wrapper of `T`, taken from JS for the plugin.
  pub(crate) fn take_slot<T: Resource>(&self, slot: &sys::Slot) -> Result<*mut c_void, JsError> {
    let mut out: *mut c_void = ptr::null_mut();
    // SAFETY: the slot is of this call; the box becomes the one of the plugin.
    let status = unsafe { (self.host.own_take)(self.raw, slot.u.val, T::DESC.type_id, &mut out) };
    match status {
      sys::OK if !out.is_null() => Ok(out),
      sys::OK => Err(JsError::type_error("the resource is closed")),
      sys::ERR_CLOSED => Err(JsError::type_error("the resource is closed")),
      sys::ERR_BORROW => Err(JsError::type_error("the resource is borrowed")),
      sys::THROW => Err(JsError::pending()),
      _ => Err(JsError::type_error(format!(
        "wants {}, got another resource",
        T::TYPE_NAME
      ))),
    }
  }
}

/// A JS value of the call, as a machine word the host reads back. It is only
/// good within the call that made it.
#[derive(Clone, Copy)]
pub struct Value<'scope> {
  word: sys::Value,
  _scope: PhantomData<&'scope ()>,
}

impl<'scope> Value<'scope> {
  /// The value of a word the host handed over.
  pub(crate) const fn from_word(word: sys::Value) -> Self {
    Self {
      word,
      _scope: PhantomData,
    }
  }

  /// The word of the value, as the host reads it.
  pub(crate) const fn word(self) -> sys::Value {
    self.word
  }

  /// Whether the value holds nothing, as the empty slot of an Option.
  #[must_use]
  pub const fn is_empty(self) -> bool {
    self.word == 0
  }
}

impl JsType for Value<'_> {
  const TAG: sys::Tag = sys::TAG_VALUE;
  const NAME: &'static str = "value";
}

/// The arguments of one call: the slots the host filled, the names of the
/// parameters and the function for the message of an error.
pub struct ArgLi<'scope> {
  env: Env<'scope>,
  name: &'static str,
  slot_li: &'scope [sys::Slot],
}

impl<'scope> ArgLi<'scope> {
  /// The arguments of a call of `name`.
  pub(crate) const fn new(
    env: Env<'scope>,
    name: &'static str,
    slot_li: &'scope [sys::Slot],
  ) -> Self {
    Self { env, name, slot_li }
  }

  /// Argument `at` as `T`. A parameter left out is a TypeError, unless the
  /// type takes an empty slot as its own value, as `Option` does.
  pub fn get<T: FromJs<'scope>>(&self, at: usize, name: &str) -> Result<T, JsError> {
    let Some(slot) = self.slot_at(at) else {
      if T::ALLOWS_MISSING {
        // SAFETY: an empty slot the host answered for this call.
        return unsafe { T::from_slot(&self.env, &none_slot()) };
      }
      return Err(self.missing(name));
    };
    if slot.tag == sys::TAG_NONE && !T::ALLOWS_MISSING {
      return Err(self.missing(name));
    }
    // SAFETY: the host filled the slots of this call.
    unsafe { T::from_slot(&self.env, slot) }.map_err(|error| self.at(error, name))
  }

  /// Argument `at` as a shared borrow of its resource until the call ends.
  pub fn borrow<T: Resource>(&self, at: usize, name: &str) -> Result<Ref<'scope, T>, JsError> {
    let (out, word) = self.borrow_at::<T>(at, name, false)?;
    Ok(Ref::new(out, word))
  }

  /// Argument `at` as the only borrow of its resource until the call ends. A
  /// borrow that conflicts with one the call took is a TypeError, not two
  /// aliases of the same value.
  pub fn borrow_mut<T: Resource>(
    &self,
    at: usize,
    name: &str,
  ) -> Result<RefMut<'scope, T>, JsError> {
    let (out, word) = self.borrow_at::<T>(at, name, true)?;
    Ok(RefMut::new(out, word))
  }

  /// The arguments from `from` on, as the `Rest` of a last parameter.
  pub fn rest(&self, from: usize) -> Vec<Value<'scope>> {
    self
      .slot_li
      .iter()
      .skip(from)
      .map(|slot| {
        // SAFETY: an argument beyond the descriptor crossed as a value.
        let word = if slot.tag == sys::TAG_VALUE {
          unsafe { slot.u.val }
        } else {
          0
        };
        Value::from_word(word)
      })
      .collect()
  }

  fn borrow_at<T: Resource>(
    &self,
    at: usize,
    name: &str,
    exclusive: bool,
  ) -> Result<(*mut c_void, Value<'scope>), JsError> {
    let Some(slot) = self.slot_at(at) else {
      return Err(self.missing(name));
    };
    if slot.tag == sys::TAG_NONE {
      return Err(self.missing(name));
    }
    if slot.tag != sys::TAG_RES {
      return Err(self.at(
        JsError::type_error(format!("wants {}, got another value", T::TYPE_NAME)),
        name,
      ));
    }
    let out = self
      .env
      .borrow_slot::<T>(slot, exclusive)
      .map_err(|error| self.at(error, name))?;
    // The wrapper is the word the host put in the slot: the guard lives no
    // longer than the call, so it names the object without keeping it.
    // SAFETY: a TAG_RES slot holds the word of the wrapper of the call.
    Ok((out, Value::from_word(unsafe { slot.u.val })))
  }

  fn slot_at(&self, at: usize) -> Option<&'scope sys::Slot> {
    self.slot_li.get(at)
  }

  fn missing(&self, name: &str) -> JsError {
    JsError::type_error(format!(
      "{}: the argument \"{}\" is missing",
      self.name, name
    ))
  }

  fn at(&self, error: JsError, name: &str) -> JsError {
    if error.is_pending() {
      error
    } else {
      error.at(&format!("{}: the argument \"{}\"", self.name, name))
    }
  }
}

// The closure of a JS function the plugin made: the call the host runs, and the
// drop of what the closure holds.
unsafe extern "C" fn closure_call<F, T>(
  raw: *mut sys::Env,
  data: *mut c_void,
  arg_li: *const sys::Slot,
  argc: u32,
  ret: *mut sys::Slot,
) -> sys::Status
where
  F: for<'a> Fn(Env<'a>, ArgLi<'a>) -> Result<T, JsError>,
  T: ToJs,
{
  let f = unsafe { &*data.cast::<F>() };
  // SAFETY: the pointers are the ones the host passes to a call of the closure,
  // and `to_slot` writes a slot of the call of `env`.
  unsafe {
    entry::run(raw, arg_li, argc, ret, "the closure", |env, arg| {
      let value = f(*env, arg)?;
      value.to_slot(env)
    })
  }
}

unsafe extern "C" fn closure_drop<F>(data: *mut c_void) {
  if data.is_null() {
    return;
  }
  // SAFETY: the host drops the data of the closure once, the data of a box of
  // `Box::into_raw`. The drop of what the closure holds stays inside the
  // guard: a panic must not unwind across the ABI.
  let _ = entry::guarded(|| drop(unsafe { Box::from_raw(data.cast::<F>()) }));
}
