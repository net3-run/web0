//! The bytes that cross without a copy (0305).
//!
//! The bytes of a JS buffer reach the plugin as a borrow for the one call:
//! [`Buf`] reads them, [`MutBuf`] writes them in place. The build enables the
//! sandbox of V8, so a buffer the plugin gives back is allocated by the host:
//! [`OwnedBuf`] writes into the memory of the host and commits it once, and a
//! [`PinnedBuf`] keeps the bytes of a value of JS past the call. Both check the
//! life of the context before they read: the close of a context frees its
//! stores, and a value of the plugin that outlived it answers no bytes.

use core::{
  cell::Cell,
  fmt,
  marker::PhantomData,
  mem::replace,
  ops::{Deref, DerefMut},
  ptr, slice,
};

use web0_plugin_sys as sys;

use crate::{
  convert::{FromJs, JsType, ToJs, tag_name},
  env::{Env, Value, call_env, host_table, value_slot},
  error::JsError,
};

/// The message of a value whose context is gone.
const CONTEXT_GONE: &str = "the context is gone";
/// The message of a buffer that crossed already.
const BUFFER_GIVEN: &str = "the buffer went over already";

/// The bytes of a JS buffer to read, borrowed for the call.
///
/// The host refuses at the boundary a value that is no `ArrayBuffer` or view,
/// and a shared buffer: another thread may change its bytes under the borrow.
/// The bytes live as long as the call does, which the lifetime says.
#[derive(Clone, Copy)]
pub struct Buf<'scope> {
  bytes: &'scope [u8],
}

impl<'scope> Buf<'scope> {
  /// The bytes themselves.
  #[must_use]
  pub const fn as_slice(&self) -> &'scope [u8] {
    self.bytes
  }
}

impl Deref for Buf<'_> {
  type Target = [u8];

  fn deref(&self) -> &[u8] {
    self.bytes
  }
}

impl AsRef<[u8]> for Buf<'_> {
  fn as_ref(&self) -> &[u8] {
    self.bytes
  }
}

impl fmt::Debug for Buf<'_> {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    f.debug_tuple("Buf").field(&self.bytes.len()).finish()
  }
}

impl JsType for Buf<'_> {
  const TAG: sys::Tag = sys::TAG_BUF;
  const NAME: &'static str = "buffer";
}

impl<'scope> FromJs<'scope> for Buf<'scope> {
  unsafe fn from_slot(_env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    if slot.tag != sys::TAG_BUF {
      return Err(wrong::<Self>(slot));
    }
    // SAFETY: the tag says the slot holds the bytes of a buffer of this call.
    let bytes = unsafe { bytes_of(slot)? };
    Ok(Self { bytes })
  }
}

/// The bytes of a JS buffer to write in place, borrowed exclusively for the
/// call.
///
/// The host refuses a shared, detached, immutable or resizable buffer, and any
/// borrow of the same backing store that conflicts with this one: a plugin never
/// holds two aliases of one memory. The type is no `Send`: the bytes belong to
/// the thread of the context.
///
/// The buffer must not be reached through `obj_get`, `arr_get`, `obj_set` or
/// `arr_set` while the borrow is held: those run the getters and the proxy traps
/// of the page, which may detach or resize the buffer in the middle of the call.
///
/// ```compile_fail
/// fn send<T: Send>(_: T) {}
/// fn check(bytes: web0_plugin::MutBuf<'_>) {
///   send(bytes);
/// }
/// ```
pub struct MutBuf<'scope> {
  bytes: &'scope mut [u8],
  // A borrow of memory of the isolate is no value to carry to another thread.
  _not_send: PhantomData<*mut ()>,
}

impl<'scope> MutBuf<'scope> {
  /// The bytes themselves.
  #[must_use]
  pub fn as_mut_slice(&mut self) -> &mut [u8] {
    self.bytes
  }
}

impl Deref for MutBuf<'_> {
  type Target = [u8];

  fn deref(&self) -> &[u8] {
    self.bytes
  }
}

impl DerefMut for MutBuf<'_> {
  fn deref_mut(&mut self) -> &mut [u8] {
    self.bytes
  }
}

impl AsRef<[u8]> for MutBuf<'_> {
  fn as_ref(&self) -> &[u8] {
    self.bytes
  }
}

impl AsMut<[u8]> for MutBuf<'_> {
  fn as_mut(&mut self) -> &mut [u8] {
    self.bytes
  }
}

impl fmt::Debug for MutBuf<'_> {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    f.debug_tuple("MutBuf").field(&self.bytes.len()).finish()
  }
}

impl JsType for MutBuf<'_> {
  const TAG: sys::Tag = sys::TAG_BUF_MUT;
  const NAME: &'static str = "writable buffer";
}

impl<'scope> FromJs<'scope> for MutBuf<'scope> {
  unsafe fn from_slot(_env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    if slot.tag != sys::TAG_BUF_MUT {
      return Err(wrong::<Self>(slot));
    }
    // SAFETY: the tag says the slot holds the bytes of a buffer this call
    // borrows exclusively, and the host gave the borrow back when it ends.
    let bytes = unsafe { bytes_of_mut(slot)? };
    Ok(Self {
      bytes,
      _not_send: PhantomData,
    })
  }
}

/// The bytes of a call as a shared slice, empty for an empty buffer and for one
/// the host refused.
///
/// # Safety
///
/// The slot holds the bytes of a buffer of the call.
unsafe fn bytes_of<'scope>(slot: &sys::Slot) -> Result<&'scope [u8], JsError> {
  // SAFETY: the tag of the slot says it holds a buffer.
  let (data, len) = unsafe { (slot.u.buf.data, slot.u.buf.len) };
  if data.is_null() {
    return if len == 0 {
      Ok(&[])
    } else {
      Err(JsError::error("the buffer has no bytes"))
    };
  }
  // SAFETY: the bytes live for the call, which is the lifetime `'scope`.
  Ok(unsafe { slice::from_raw_parts(data, len) })
}

/// The bytes of a call as an exclusive slice, empty for an empty buffer.
///
/// # Safety
///
/// The slot holds the bytes of a buffer the call borrows exclusively.
unsafe fn bytes_of_mut<'scope>(slot: &sys::Slot) -> Result<&'scope mut [u8], JsError> {
  // SAFETY: the tag of the slot says it holds a buffer.
  let (data, len) = unsafe { (slot.u.buf.data, slot.u.buf.len) };
  if data.is_null() {
    return if len == 0 {
      Ok(empty_mut())
    } else {
      Err(JsError::error("the buffer has no bytes"))
    };
  }
  // SAFETY: the bytes live for the call, and the host lent them to no other
  // borrow.
  Ok(unsafe { slice::from_raw_parts_mut(data.cast_mut(), len) })
}

// A zero-length slice of no memory: a null pointer is no slice to make, and a
// dangling one is the address of nothing.
fn empty_mut<'scope>() -> &'scope mut [u8] {
  // SAFETY: a zero-length slice of a dangling pointer reads and writes nothing.
  unsafe { slice::from_raw_parts_mut(ptr::NonNull::<u8>::dangling().as_ptr(), 0) }
}

fn wrong<T: JsType>(slot: &sys::Slot) -> JsError {
  JsError::type_error(format!("wants {}, got {}", T::NAME, tag_name(slot.tag)))
}

/// A reference to the life of the bytes of the context (0305). The host marks it
/// dead when the context closes, before it frees the stores, so a value of the
/// plugin that outlives its context reads the flag instead of freed memory.
pub(crate) struct Live {
  raw: *mut sys::BufLive,
  alive: sys::BufLiveAliveFn,
  release: sys::BufLiveReleaseFn,
}

impl Live {
  /// # Safety
  ///
  /// `raw` is a reference the host handed over, and the two calls are the ones
  /// of its context.
  pub(crate) const unsafe fn new(
    raw: *mut sys::BufLive,
    alive: sys::BufLiveAliveFn,
    release: sys::BufLiveReleaseFn,
  ) -> Self {
    Self {
      raw,
      alive,
      release,
    }
  }

  /// Whether the context of the bytes still lives.
  fn is_alive(&self) -> bool {
    // SAFETY: the reference keeps the block for the life of this value, and the
    // check is the one of the host.
    unsafe { (self.alive)(self.raw) != 0 }
  }
}

impl Drop for Live {
  fn drop(&mut self) {
    // SAFETY: this value gave the reference back once, and no other value holds
    // it.
    unsafe { (self.release)(self.raw) };
  }
}

/// The bytes a plugin gives to JS.
///
/// The host allocates the bytes inside the sandbox of V8: [`OwnedBuf::new`]
/// asks for `len` zeroed bytes and the plugin writes them in place, and a value
/// made from bytes of the plugin ([`From<Vec<u8>>`], [`From<Box<[u8]>>`]) costs
/// one copy on the way out. The commit happens once, when the value crosses; an
/// allocation that never crossed is freed by [`Drop`], and one left by a call
/// that could not commit is freed by the close of the context.
///
/// The bytes of an allocation are the ones of the context: after the context
/// closes, [`Self::as_slice`] and [`Self::as_mut_slice`] answer an empty slice.
pub struct OwnedBuf {
  state: State,
  /// Whether the bytes crossed: the value commits once, and a commit the host
  /// refuses leaves the bytes with the plugin.
  given: Cell<bool>,
  /// The life of the allocation, for a value whose bytes the host made; none
  /// for bytes of the plugin, which live as long as the value does.
  live: Option<Live>,
  /// The env of the call that made the value: the drop calls the host only on
  /// that context, and on no other one of the thread.
  owner: *mut sys::Env,
  // A reference to the bytes of a context is no value to carry elsewhere.
  _not_send: PhantomData<*mut ()>,
}

/// What an [`OwnedBuf`] holds, until it crosses.
enum State {
  /// An allocation of the host the plugin writes, not committed yet.
  Pending {
    token: u64,
    len: usize,
    data: *mut u8,
  },
  /// Bytes the plugin holds; the host copies them once when the value crosses,
  /// and the value keeps them until it drops.
  Bytes(Vec<u8>),
}

impl OwnedBuf {
  /// `len` zeroed bytes the host allocates inside the sandbox, for the plugin to
  /// fill.
  pub fn new(env: &Env<'_>, len: usize) -> Result<Self, JsError> {
    // SAFETY: the env is the one of the call.
    let live = unsafe { env.live() }.ok_or_else(|| JsError::error(CONTEXT_GONE))?;
    // SAFETY: the env is the one of the call, and the host owns the allocation
    // until a commit or an abort.
    let (token, data) = unsafe { env.buf_alloc(len)? };
    Ok(Self {
      state: State::Pending { token, len, data },
      given: Cell::new(false),
      live: Some(live),
      owner: env.raw(),
      _not_send: PhantomData,
    })
  }

  /// The bytes the plugin already holds.
  #[must_use]
  pub fn from_bytes(bytes: Vec<u8>) -> Self {
    Self {
      state: State::Bytes(bytes),
      given: Cell::new(false),
      live: None,
      owner: ptr::null_mut(),
      _not_send: PhantomData,
    }
  }

  /// The number of bytes, 0 once the bytes of the context are gone.
  #[must_use]
  pub fn len(&self) -> usize {
    match &self.state {
      State::Pending { len, .. } => {
        if self.is_live() && !self.given.get() {
          *len
        } else {
          0
        }
      }
      State::Bytes(bytes) => bytes.len(),
    }
  }

  /// Whether there are no bytes.
  #[must_use]
  pub fn is_empty(&self) -> bool {
    self.len() == 0
  }

  /// The bytes themselves, empty once the bytes of the context are gone, and
  /// empty after the value crossed: JS owns them then.
  #[must_use]
  pub fn as_slice(&self) -> &[u8] {
    match &self.state {
      State::Pending { len, data, .. } => {
        if !self.is_live() || self.given.get() || data.is_null() {
          return &[];
        }
        // SAFETY: the allocation is `len` zeroed bytes of the host, live until
        // the context closes, and this value holds no other borrow of them.
        unsafe { slice::from_raw_parts(*data, *len) }
      }
      State::Bytes(bytes) => bytes,
    }
  }

  /// The bytes themselves to write, empty once the bytes of the context are
  /// gone.
  #[must_use]
  pub fn as_mut_slice(&mut self) -> &mut [u8] {
    let usable = self.is_live() && !self.given.get();
    match &mut self.state {
      State::Pending { len, data, .. } => {
        if !usable || data.is_null() {
          return empty_mut();
        }
        // SAFETY: the allocation is `len` bytes of the host, live until the
        // context closes, and this is the only borrow of them.
        unsafe { slice::from_raw_parts_mut(*data, *len) }
      }
      State::Bytes(bytes) => bytes,
    }
  }

  // Whether the bytes of the context, where the value has some, still live.
  fn is_live(&self) -> bool {
    self.live.as_ref().is_none_or(Live::is_alive)
  }

  // Whether `env` is the context that made the value: the host calls of a drop
  // only run there.
  fn owns(&self, env: *mut sys::Env) -> bool {
    env == self.owner
  }
}

impl From<Vec<u8>> for OwnedBuf {
  fn from(bytes: Vec<u8>) -> Self {
    Self::from_bytes(bytes)
  }
}

impl From<Box<[u8]>> for OwnedBuf {
  fn from(bytes: Box<[u8]>) -> Self {
    Self::from_bytes(bytes.into_vec())
  }
}

impl fmt::Debug for OwnedBuf {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    f.debug_tuple("OwnedBuf").field(&self.len()).finish()
  }
}

impl JsType for OwnedBuf {
  const TAG: sys::Tag = sys::TAG_VALUE;
  const NAME: &'static str = "buffer";
}

impl ToJs for OwnedBuf {
  unsafe fn to_slot(&self, env: &Env<'_>) -> Result<sys::Slot, JsError> {
    if self.given.get() {
      return Err(JsError::error(BUFFER_GIVEN));
    }
    match &self.state {
      State::Pending { token, len, .. } => {
        if !self.is_live() {
          return Err(JsError::error(CONTEXT_GONE));
        }
        // SAFETY: the env is the one of the call, and the allocation is the one
        // the host made for this value.
        match unsafe { env.buf_commit(*token, *len) } {
          Ok(word) => {
            self.given.set(true);
            Ok(value_slot(word))
          }
          Err(error) => Err(error),
        }
      }
      State::Bytes(bytes) => {
        // The value keeps its bytes: a slice the caller took before the value
        // crossed still points at the memory of the plugin.
        let _live = unsafe { env.live() }.ok_or_else(|| JsError::error(CONTEXT_GONE))?;
        // SAFETY: the env is the one of the call, and the host copies the bytes
        // before it returns.
        match unsafe { env.buf_new(bytes) } {
          Ok(word) => {
            self.given.set(true);
            Ok(value_slot(word))
          }
          Err(error) => Err(error),
        }
      }
    }
  }
}

impl Drop for OwnedBuf {
  fn drop(&mut self) {
    if self.given.get() {
      return;
    }
    let State::Pending { token, .. } = &self.state else {
      return;
    };
    // The host frees an allocation that never crossed, on the thread of its
    // context: a value dropped on another context, or after the close, leaves
    // it to the close of the context.
    let Some(env) = call_env().filter(|env| self.owns(*env)) else {
      return;
    };
    if !self.is_live() {
      return;
    }
    // SAFETY: the env is the context of the allocation, the value never
    // committed it, and the context still lives.
    let _ = unsafe { abort_buf(env, *token) };
  }
}

/// Aborts `token` on the host of `env`: false where the host takes no abort.
///
/// # Safety
///
/// `env` is the context that made the allocation, and `token` is one it never
/// committed.
unsafe fn abort_buf(env: *mut sys::Env, token: u64) -> bool {
  let Some(host) = host_table() else {
    return false;
  };
  let Some(abort) = host.buf_abort else {
    return false;
  };
  // SAFETY: the env and the token are the ones of the context.
  unsafe { abort(env, token) };
  true
}

/// The bytes of a value of JS, kept past the call: the host pins the backing
/// store, and the value reads the flag of the context before it hands out the
/// bytes. Once the context closed, the value answers an empty slice, and its
/// [`Drop`] leaves the pin to the close.
///
/// The value must be an `ArrayBuffer` or a view of one that is neither shared,
/// detached, immutable nor resizable. JS must not write the bytes while the pin
/// is held: the plugin sees no write, and the two sides would disagree.
///
/// ```compile_fail
/// fn send<T: Send>(_: T) {}
/// fn check(bytes: web0_plugin::PinnedBuf) {
///   send(bytes);
/// }
/// ```
pub struct PinnedBuf {
  data: *const u8,
  len: usize,
  pin: sys::BufPin,
  live: Live,
  /// The env of the call that took the pin: its drop calls the host only there.
  owner: *mut sys::Env,
  // The bytes belong to the isolate: no work of another thread reads them.
  _not_send: PhantomData<*mut ()>,
}

impl JsType for PinnedBuf {
  const TAG: sys::Tag = sys::TAG_VALUE;
  const NAME: &'static str = "buffer";
}

impl<'scope> FromJs<'scope> for PinnedBuf {
  unsafe fn from_slot(env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    if slot.tag != sys::TAG_VALUE {
      return Err(wrong::<Self>(slot));
    }
    // SAFETY: the slot came from the caller of this conversion.
    let value = unsafe { Value::from_slot(env, slot) }?;
    // The pin outlives the call, which is what lets an `async fn` hold it
    // across an await.
    env.pin(value)
  }
}

impl PinnedBuf {
  /// # Safety
  ///
  /// `data` is `len` bytes of a pinned store, `pin` is its pin, and `live` is a
  /// reference to the life of the context that pinned it.
  pub(crate) const unsafe fn new(
    data: *const u8,
    len: usize,
    pin: sys::BufPin,
    live: Live,
    owner: *mut sys::Env,
  ) -> Self {
    Self {
      data,
      len,
      pin,
      live,
      owner,
      _not_send: PhantomData,
    }
  }

  /// The number of bytes, 0 once the bytes of the context are gone.
  #[must_use]
  pub fn len(&self) -> usize {
    if self.live.is_alive() { self.len } else { 0 }
  }

  /// Whether there are no bytes.
  #[must_use]
  pub fn is_empty(&self) -> bool {
    self.len() == 0
  }
}

impl Deref for PinnedBuf {
  type Target = [u8];

  fn deref(&self) -> &[u8] {
    if self.data.is_null() || !self.live.is_alive() {
      return &[];
    }
    // SAFETY: the store of the pin holds `len` bytes until the pin is released,
    // and the context has not closed.
    unsafe { slice::from_raw_parts(self.data, self.len) }
  }
}

impl AsRef<[u8]> for PinnedBuf {
  fn as_ref(&self) -> &[u8] {
    self
  }
}

impl fmt::Debug for PinnedBuf {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    f.debug_tuple("PinnedBuf").field(&self.len()).finish()
  }
}

impl Drop for PinnedBuf {
  fn drop(&mut self) {
    let pin = replace(&mut self.pin, 0);
    if pin == 0 {
      return;
    }
    // A pin dropped on another context, or after the close, stays in the table
    // of its own context, which releases it when it goes away.
    let Some(env) = call_env().filter(|env| *env == self.owner) else {
      return;
    };
    if !self.live.is_alive() {
      return;
    }
    let Some(host) = host_table() else {
      return;
    };
    let Some(unpin) = host.buf_unpin else {
      return;
    };
    // SAFETY: the env is the context of the pin, and the pin is the one this
    // value took.
    unsafe { unpin(env, pin) };
  }
}
