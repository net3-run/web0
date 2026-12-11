//! The error a plugin hands to JavaScript: a class, a message and an optional
//! numeric code.

use core::fmt;
use std::{error::Error, io};

/// The JS class of an exception.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ErrorKind {
  /// A plain <code>Error</code>.
  Error,
  /// A <code>TypeError</code>.
  Type,
  /// A <code>RangeError</code>.
  Range,
  /// The class of [`JsError::class`], an <code>Error</code> that wears that
  /// name.
  Custom,
}

impl ErrorKind {
  /// The kind as the ABI numbers it.
  pub(crate) const fn abi(self) -> web0_plugin_sys::ErrKind {
    match self {
      ErrorKind::Error => web0_plugin_sys::ERR_KIND_ERROR,
      ErrorKind::Type => web0_plugin_sys::ERR_KIND_TYPE,
      ErrorKind::Range => web0_plugin_sys::ERR_KIND_RANGE,
      ErrorKind::Custom => web0_plugin_sys::ERR_KIND_CUSTOM,
    }
  }
}

/// An error an exported function may answer with: the entry throws it as the
/// JS exception of its kind.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct JsError {
  kind: ErrorKind,
  class: Option<String>,
  message: String,
  code: Option<i32>,
  /// The host already threw the exception; the entry only returns THROW.
  pending: bool,
}

impl JsError {
  /// An error of `kind` with `message`.
  #[must_use]
  pub fn new(kind: ErrorKind, message: impl Into<String>) -> Self {
    Self {
      kind,
      class: None,
      message: message.into(),
      code: None,
      pending: false,
    }
  }

  /// A plain <code>Error</code>.
  #[must_use]
  pub fn error(message: impl Into<String>) -> Self {
    Self::new(ErrorKind::Error, message)
  }

  /// A <code>TypeError</code>.
  #[must_use]
  pub fn type_error(message: impl Into<String>) -> Self {
    Self::new(ErrorKind::Type, message)
  }

  /// A <code>RangeError</code>.
  #[must_use]
  pub fn range_error(message: impl Into<String>) -> Self {
    Self::new(ErrorKind::Range, message)
  }

  /// An error that wears `class` as its name.
  #[must_use]
  pub fn custom(class: impl Into<String>, message: impl Into<String>) -> Self {
    let mut error = Self::new(ErrorKind::Custom, message);
    error.class = Some(class.into());
    error
  }

  /// A plain <code>Error</code> of any error type, whose text is its message.
  #[must_use]
  pub fn from_error(error: impl Error) -> Self {
    Self::error(error.to_string())
  }

  /// The same error with `code` on it.
  #[must_use]
  pub fn with_code(mut self, code: i32) -> Self {
    self.code = Some(code);
    self
  }

  /// The class of the error.
  #[must_use]
  pub fn kind(&self) -> ErrorKind {
    self.kind
  }

  /// The name a custom class wears.
  #[must_use]
  pub fn class(&self) -> Option<&str> {
    self.class.as_deref()
  }

  /// The message of the error.
  #[must_use]
  pub fn message(&self) -> &str {
    &self.message
  }

  /// The numeric code of the error, where it has one.
  #[must_use]
  pub fn code(&self) -> Option<i32> {
    self.code
  }

  /// Whether the host threw the exception already and the entry has only to
  /// answer THROW.
  #[must_use]
  pub(crate) fn is_pending(&self) -> bool {
    self.pending
  }

  /// The same error with `place` in front of its message: `add: the argument
  /// "a" wants number`.
  #[must_use]
  pub(crate) fn at(&self, place: &str) -> Self {
    let mut error = self.clone();
    error.message = format!("{place} {}", self.message);
    error
  }

  /// The error of a host call that threw on its own.
  pub(crate) fn pending() -> Self {
    let mut error = Self::new(ErrorKind::Error, "");
    error.pending = true;
    error
  }

  /// The error of a call of a function of the page that threw: the exception
  /// stays pending on the context, and the host named its text (0308).
  pub(crate) fn pending_text(message: impl Into<String>) -> Self {
    let mut error = Self::new(ErrorKind::Error, message);
    error.pending = true;
    error
  }
}

impl fmt::Display for JsError {
  fn fmt(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
    out.write_str(&self.message)
  }
}

impl Error for JsError {}

impl From<&str> for JsError {
  fn from(message: &str) -> Self {
    Self::error(message)
  }
}

impl From<String> for JsError {
  fn from(message: String) -> Self {
    Self::error(message)
  }
}

impl From<io::Error> for JsError {
  fn from(error: io::Error) -> Self {
    Self::error(error.to_string())
  }
}
