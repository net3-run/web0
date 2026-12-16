//! The three traits between Rust and JS, and their implementations for the
//! types a plugin hands across.

use core::{any::type_name, slice, str};
use std::sync::OnceLock;

use web0_plugin_sys as sys;

use crate::{
  arena,
  env::{Env, Value, none_slot},
  error::JsError,
};

/// The tag a slot of the type carries across the boundary.
pub trait JsType {
  /// The tag of one argument or one return value of the type.
  const TAG: sys::Tag;
  /// The type as an error message names it.
  const NAME: &'static str;
}

/// A JS value turned into a Rust one, read from the slot the host filled.
pub trait FromJs<'scope>: JsType + Sized {
  /// Whether a missing slot is the value itself, as for `Option`.
  const ALLOWS_MISSING: bool = false;

  /// Reads the value of `slot`.
  ///
  /// # Safety
  ///
  /// `slot` is one the host filled for this call, or one this crate made from
  /// such a slot. A slot built by hand may name any bytes as a string or a
  /// buffer.
  unsafe fn from_slot(env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError>;
}

/// A Rust value turned into a slot the host reads.
pub trait ToJs: JsType {
  /// Writes the value into a slot of the call of `env`.
  ///
  /// # Safety
  ///
  /// `env` is the env of the call the returned slot is read in.
  unsafe fn to_slot(&self, env: &Env<'_>) -> Result<sys::Slot, JsError>;
}

/// The JS type of a tag, in the message of an error.
pub(crate) fn tag_name(tag: sys::Tag) -> &'static str {
  match tag {
    sys::TAG_NONE => "nothing",
    sys::TAG_BOOL => "boolean",
    sys::TAG_I32 | sys::TAG_U32 | sys::TAG_I64 | sys::TAG_U64 | sys::TAG_F64 => "number",
    sys::TAG_PTR | sys::TAG_RES => "resource",
    sys::TAG_BUF => "buffer",
    sys::TAG_BUF_MUT => "writable buffer",
    sys::TAG_STR => "string",
    sys::TAG_VALUE => "value",
    sys::TAG_FN => "function",
    sys::TAG_FUTURE => "future",
    _ => "value",
  }
}

pub(crate) fn wrong<T: JsType>(slot: &sys::Slot) -> JsError {
  JsError::type_error(format!("wants {}, got {}", T::NAME, tag_name(slot.tag)))
}

/// The bytes of a string slot.
///
/// # Safety
///
/// The bytes of the slot live for the call, which is the lifetime `'scope` the
/// caller picks.
unsafe fn bytes_of<'scope>(slot: &sys::Slot) -> Result<&'scope [u8], JsError> {
  // SAFETY: the tag of the slot says it holds a string.
  let (data, len) = unsafe { (slot.u.str.data, slot.u.str.len) };
  if data.is_null() {
    // The host answers "" as no bytes, and a length without a pointer is no
    // text at all.
    return if len == 0 {
      Ok(&[])
    } else {
      Err(JsError::error("the string has no bytes"))
    };
  }
  // SAFETY: the host keeps the UTF-8 bytes of the slot for the call.
  Ok(unsafe { slice::from_raw_parts(data.cast::<u8>(), len) })
}

fn text_of(bytes: &[u8]) -> Result<&str, JsError> {
  str::from_utf8(bytes).map_err(|_| JsError::error("the string is not UTF-8"))
}

fn str_slot(data: *const u8, len: usize) -> sys::Slot {
  sys::Slot {
    tag: sys::TAG_STR,
    u: sys::SlotU {
      str: sys::Str {
        data: data.cast(),
        len,
      },
    },
  }
}

impl JsType for () {
  const TAG: sys::Tag = sys::TAG_NONE;
  const NAME: &'static str = "nothing";
}

impl<'scope> FromJs<'scope> for () {
  // A function of the page that answers nothing, and one that answers
  // undefined, are both the empty slot.
  const ALLOWS_MISSING: bool = true;

  unsafe fn from_slot(_env: &Env<'scope>, _slot: &sys::Slot) -> Result<Self, JsError> {
    Ok(())
  }
}

impl ToJs for () {
  unsafe fn to_slot(&self, _env: &Env<'_>) -> Result<sys::Slot, JsError> {
    Ok(none_slot())
  }
}

impl JsType for bool {
  const TAG: sys::Tag = sys::TAG_BOOL;
  const NAME: &'static str = "boolean";
}

impl<'scope> FromJs<'scope> for bool {
  unsafe fn from_slot(_env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    if slot.tag != Self::TAG {
      return Err(wrong::<Self>(slot));
    }
    // SAFETY: the tag says which member of the union holds the value.
    Ok(unsafe { slot.u.b != 0 })
  }
}

impl ToJs for bool {
  unsafe fn to_slot(&self, _env: &Env<'_>) -> Result<sys::Slot, JsError> {
    Ok(sys::Slot {
      tag: Self::TAG,
      u: sys::SlotU {
        b: i32::from(*self),
      },
    })
  }
}

macro_rules! scalar {
  ($rust:ty, $tag:expr, $field:ident, $name:literal) => {
    impl JsType for $rust {
      const TAG: sys::Tag = $tag;
      const NAME: &'static str = $name;
    }

    impl<'scope> FromJs<'scope> for $rust {
      unsafe fn from_slot(_env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
        if slot.tag != Self::TAG {
          return Err(wrong::<Self>(slot));
        }
        // SAFETY: the tag says which member of the union holds the value.
        Ok(unsafe { slot.u.$field })
      }
    }

    impl ToJs for $rust {
      unsafe fn to_slot(&self, _env: &Env<'_>) -> Result<sys::Slot, JsError> {
        Ok(sys::Slot {
          tag: Self::TAG,
          u: sys::SlotU { $field: *self },
        })
      }
    }
  };
}

scalar!(i32, sys::TAG_I32, i32, "number");
scalar!(u32, sys::TAG_U32, u32, "number");
scalar!(i64, sys::TAG_I64, i64, "number");
scalar!(u64, sys::TAG_U64, u64, "number");
scalar!(f64, sys::TAG_F64, f64, "number");

impl JsType for String {
  const TAG: sys::Tag = sys::TAG_STR;
  const NAME: &'static str = "string";
}

impl<'scope> FromJs<'scope> for String {
  unsafe fn from_slot(_env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    if slot.tag != Self::TAG {
      return Err(wrong::<Self>(slot));
    }
    // SAFETY: the host keeps the bytes of the slot for the call.
    let bytes = unsafe { bytes_of(slot)? };
    Ok(text_of(bytes)?.to_owned())
  }
}

impl ToJs for String {
  unsafe fn to_slot(&self, _env: &Env<'_>) -> Result<sys::Slot, JsError> {
    // The host reads the slot after the entry returns, so the bytes outlive
    // the String in the arena of the thread.
    let (data, len) = arena::retain(self);
    Ok(str_slot(data, len))
  }
}

impl JsType for &str {
  const TAG: sys::Tag = sys::TAG_STR;
  const NAME: &'static str = "string";
}

impl<'scope> FromJs<'scope> for &'scope str {
  unsafe fn from_slot(_env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    if slot.tag != Self::TAG {
      return Err(wrong::<Self>(slot));
    }
    // SAFETY: the bytes of the slot live for the call, which is 'scope.
    let bytes: &'scope [u8] = unsafe { bytes_of(slot)? };
    text_of(bytes)
  }
}

impl ToJs for &str {
  unsafe fn to_slot(&self, _env: &Env<'_>) -> Result<sys::Slot, JsError> {
    // A borrow already lives as long as the call the host reads it in.
    Ok(str_slot(self.as_ptr(), self.len()))
  }
}

impl<T: JsType> JsType for Option<T> {
  const TAG: sys::Tag = T::TAG;
  const NAME: &'static str = T::NAME;
}

impl<'scope, T: FromJs<'scope>> FromJs<'scope> for Option<T> {
  const ALLOWS_MISSING: bool = true;

  unsafe fn from_slot(env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    if slot.tag == sys::TAG_NONE {
      return Ok(None);
    }
    // SAFETY: the slot came from the caller of this conversion.
    unsafe { T::from_slot(env, slot) }.map(Some)
  }
}

impl<T: ToJs> ToJs for Option<T> {
  unsafe fn to_slot(&self, env: &Env<'_>) -> Result<sys::Slot, JsError> {
    match self {
      // SAFETY: the env is the one of the call.
      Some(value) => unsafe { value.to_slot(env) },
      None => Ok(none_slot()),
    }
  }
}

/// The greatest number of elements one array crosses with; an array of more is
/// a type the plugin does not take.
const MAX_ELEMENTS: usize = 1 << 20;

/// The number of elements one call of the host reads or writes: a `Vec<T>`
/// crosses in batches of this size, with the tail in one last call.
const ELEMENT_BATCH: usize = 64;

/// The id of `length`, interned once for the process.
fn length_key(env: &Env<'_>) -> u32 {
  static LENGTH: OnceLock<u32> = OnceLock::new();
  env.key_cached(&LENGTH, "length")
}

impl<T: JsType> JsType for Vec<T> {
  const TAG: sys::Tag = sys::TAG_VALUE;
  const NAME: &'static str = "array";
}

impl<'scope, T: FromJs<'scope>> FromJs<'scope> for Vec<T> {
  unsafe fn from_slot(env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    // SAFETY: the slot came from the caller of this conversion.
    let arr = unsafe { Value::from_slot(env, slot) }?;
    // The length decides how many elements there are: a hole is an element
    // the host does not own, and `T` refuses it unless it takes an empty slot.
    let len: u32 = env.get(arr, length_key(env), "the array")?;
    let Some(len) = usize::try_from(len).ok().filter(|len| *len <= MAX_ELEMENTS) else {
      return Err(JsError::type_error("the array is too long"));
    };
    let mut value_li = Vec::with_capacity(len);
    let mut slot_li = [none_slot(); ELEMENT_BATCH];
    let mut at = 0usize;
    while at < len {
      let count = (len - at).min(ELEMENT_BATCH);
      // The length is bounded by MAX_ELEMENTS, so the index fits a u32.
      env.at_batch::<T>(arr, at as u32, &mut slot_li[..count])?;
      for slot in &slot_li[..count] {
        if slot.tag == sys::TAG_NONE && !T::ALLOWS_MISSING {
          return Err(JsError::type_error("the element is missing"));
        }
        // SAFETY: the host filled the slots for this call.
        value_li.push(unsafe { T::from_slot(env, slot)? });
      }
      at += count;
    }
    Ok(value_li)
  }
}

impl<T: ToJs> ToJs for Vec<T> {
  unsafe fn to_slot(&self, env: &Env<'_>) -> Result<sys::Slot, JsError> {
    if self.len() > MAX_ELEMENTS {
      return Err(JsError::type_error("the array is too long"));
    }
    let len =
      u32::try_from(self.len()).map_err(|_| JsError::type_error("the array is too long"))?;
    let arr = env.new_array(len);
    let mut slot_li = [none_slot(); ELEMENT_BATCH];
    let mut at = 0usize;
    for chunk in self.chunks(ELEMENT_BATCH) {
      let count = chunk.len();
      for (slot, value) in slot_li[..count].iter_mut().zip(chunk) {
        // SAFETY: the env is the one of the call.
        *slot = unsafe { value.to_slot(env)? };
      }
      // The length is bounded by MAX_ELEMENTS, so the index fits a u32.
      env.put_batch(arr, at as u32, &slot_li[..count])?;
      at += count;
    }
    // SAFETY: the env is the one of the call.
    unsafe { Value::to_slot(&arr, env) }
  }
}

/// The rest of the arguments of a call: a `Rest<Value>` last parameter takes
/// what the function does not name.
pub struct Rest<T>(pub Vec<T>);

impl<T: JsType> JsType for Rest<T> {
  const TAG: sys::Tag = sys::TAG_VALUE;
  const NAME: &'static str = "array";
}

macro_rules! tuple {
  ($len:literal, $(($at:tt, $ty:ident)),+) => {
    impl<$($ty: JsType),+> JsType for ($($ty,)+) {
      const TAG: sys::Tag = sys::TAG_VALUE;
      const NAME: &'static str = "array";
    }

    impl<'scope, $($ty: FromJs<'scope>),+> FromJs<'scope> for ($($ty,)+) {
      unsafe fn from_slot(env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
        // SAFETY: the slot came from the caller of this conversion.
        let arr = unsafe { Value::from_slot(env, slot) }?;
        Ok(($(
          env.at::<$ty>(arr, $at, concat!("the element ", stringify!($at)))?,
        )+))
      }
    }

    impl<$($ty: ToJs),+> ToJs for ($($ty,)+) {
      unsafe fn to_slot(&self, env: &Env<'_>) -> Result<sys::Slot, JsError> {
        let arr = env.new_array($len);
        $(
          env.put(arr, $at, &self.$at)?;
        )+
        // SAFETY: the env is the one of the call.
        unsafe { Value::to_slot(&arr, env) }
      }
    }
  };
}

tuple!(2, (0, A), (1, B));
tuple!(3, (0, A), (1, B), (2, C));
tuple!(4, (0, A), (1, B), (2, C), (3, D));

impl<'scope> FromJs<'scope> for Value<'scope> {
  unsafe fn from_slot(_env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
    if slot.tag != sys::TAG_VALUE {
      return Err(wrong::<Self>(slot));
    }
    // SAFETY: the tag says the union holds the word of a value of the call.
    Ok(Value::from_word(unsafe { slot.u.val }))
  }
}

impl<'scope> ToJs for Value<'scope> {
  unsafe fn to_slot(&self, _env: &Env<'_>) -> Result<sys::Slot, JsError> {
    Ok(sys::Slot {
      tag: sys::TAG_VALUE,
      u: sys::SlotU { val: self.word() },
    })
  }
}

/// The number of a wider kind in the range of a narrow one. The host marshals
/// the tag alone, so the range of the type the plugin names is checked here,
/// and the fast entry of 0307 checks it again on the value of the call.
pub fn narrow<W, N: TryFrom<W>>(wide: W) -> Result<N, JsError> {
  N::try_from(wide).map_err(|_| {
    JsError::range_error(format!(
      "the number is out of the range of {}",
      type_name::<N>()
    ))
  })
}

/// A 32 bit scalar of a fast entry, from the double V8 hands over. The entry
/// checks the integrality and the range the slow path checks: V8 cuts a value
/// past the width of the type, where both paths throw.
#[doc(hidden)]
pub trait FastInt: Sized {
  /// The value of the call, in the range of the type.
  fn of_f64(value: f64) -> Result<Self, JsError>;
}

macro_rules! fast_int {
  ($rust:ty, $min:expr, $max:expr) => {
    impl FastInt for $rust {
      fn of_f64(value: f64) -> Result<Self, JsError> {
        if !value.is_finite() || value.trunc() != value {
          return Err(JsError::type_error("wants integer, got number"));
        }
        if value < $min || value > $max {
          return Err(JsError::range_error(format!(
            "is out of the range of {}",
            stringify!($rust)
          )));
        }
        // The value is whole and inside the range of the type.
        Ok(value as $rust)
      }
    }
  };
}

fast_int!(i32, i32::MIN as f64, i32::MAX as f64);
fast_int!(u32, 0.0, u32::MAX as f64);

macro_rules! fast_narrow {
  ($rust:ty, $wide:ty) => {
    impl FastInt for $rust {
      fn of_f64(value: f64) -> Result<Self, JsError> {
        let wide: $wide = <$wide>::of_f64(value)?;
        narrow(wide)
      }
    }
  };
}

fast_narrow!(i8, i32);
fast_narrow!(i16, i32);
fast_narrow!(u8, u32);
fast_narrow!(u16, u32);

/// The 32 bit scalar of a fast entry, from the double V8 hands over.
#[doc(hidden)]
pub fn fast_int<T: FastInt>(value: f64) -> Result<T, JsError> {
  T::of_f64(value)
}

/// A scalar of a narrower type than its tag carries: the host marshals the
/// tag, and the range of the type is checked on the way in.
macro_rules! narrow_scalar {
  ($rust:ty, $tag:expr, $field:ident) => {
    impl JsType for $rust {
      const TAG: sys::Tag = $tag;
      const NAME: &'static str = "number";
    }

    impl<'scope> FromJs<'scope> for $rust {
      unsafe fn from_slot(_env: &Env<'scope>, slot: &sys::Slot) -> Result<Self, JsError> {
        if slot.tag != Self::TAG {
          return Err(wrong::<Self>(slot));
        }
        // SAFETY: the tag says which member of the union holds the value.
        narrow(unsafe { slot.u.$field })
      }
    }

    impl ToJs for $rust {
      unsafe fn to_slot(&self, _env: &Env<'_>) -> Result<sys::Slot, JsError> {
        Ok(sys::Slot {
          tag: Self::TAG,
          u: sys::SlotU { $field: *self as _ },
        })
      }
    }
  };
}

narrow_scalar!(i8, sys::TAG_I32, i32);
narrow_scalar!(i16, sys::TAG_I32, i32);
narrow_scalar!(u8, sys::TAG_U32, u32);
narrow_scalar!(u16, sys::TAG_U32, u32);
narrow_scalar!(isize, sys::TAG_I64, i64);
narrow_scalar!(usize, sys::TAG_U64, u64);
