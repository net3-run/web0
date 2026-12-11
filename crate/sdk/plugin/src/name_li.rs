//! The table of the names of the arguments of one function, as a static the
//! descriptor points at. A static of raw pointers is not `Sync`, while the
//! table is only ever read.

use core::ffi::c_char;

/// The names of the arguments of one function.
pub struct NameLi<const N: usize>([*const c_char; N]);

// SAFETY: the pointers are to C strings that live for the program, and a
// shared reference only reads the table.
unsafe impl<const N: usize> Sync for NameLi<N> {}

impl<const N: usize> NameLi<N> {
  /// The table of `N` names.
  ///
  /// # Safety
  ///
  /// Every pointer names a C string that lives for the whole program: the
  /// table outlives every call and is read from any thread.
  #[must_use]
  pub const unsafe fn new(arg_name_li: [*const c_char; N]) -> Self {
    Self(arg_name_li)
  }

  /// The first name, as the descriptor holds it.
  #[must_use]
  pub const fn as_ptr(&self) -> *const *const c_char {
    self.0.as_ptr()
  }
}
