//! What is wrong with a grant.

use std::{error::Error, fmt};

/// A name that is not in the vocabulary. A mistyped grant is refused, never
/// taken for a smaller one.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct UnknownName<'a>(pub &'a str);

impl fmt::Display for UnknownName<'_> {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    write!(f, "`{}` is not a capability", self.0)
  }
}

impl Error for UnknownName<'_> {}
