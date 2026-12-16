//! The error a plugin hands to JavaScript: a class, a message and an optional
//! numeric code.

use core::fmt;
#[cfg(feature = "host")]
use core::slice::from_raw_parts;
use std::{borrow::Cow, error::Error, io};

use web0_plugin_sys as sys;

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

/// What a call of the host answered instead of a value.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HostErrorKind {
  /// The caller may not do this with the window.
  NotAllowed,
  /// The caller has no window: its frame is gone, or more than one window
  /// could be the one of its origin.
  NoWindow,
  /// The platform cannot do it, or not at runtime.
  Unsupported,
  /// The value is not in a state the call takes: the client is shutting down.
  State,
  /// The call or the resource is closed.
  Closed,
  /// The plugin and this client do not share an ABI.
  Abi,
  /// The args of the call are malformed.
  Arg,
  /// The call is not done yet: the next poll reads it again.
  Pending,
  /// The host answered a status this SDK does not know.
  Status,
}

/// What a call of the host failed with. The message and the code of the host
/// ride along where it gave them; the text of the kind is the one of this SDK
/// where it did not, and costs no allocation.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct HostError {
  /// What kind of refusal the host answered.
  pub kind: HostErrorKind,
  /// The code of the host, 0 where it gave none.
  pub code: i32,
  /// What the host said, or the text of this kind.
  pub message: Cow<'static, str>,
}

// The text of each status, as the host writes it (embed/plugin/status.h): a
// refusal of the host that carries no message of its own reads the same on
// both sides.
const NOT_ALLOWED_TEXT: &str = "the call was refused";
const NO_WINDOW_TEXT: &str = "there is no such window";
const UNSUPPORTED_TEXT: &str = "the platform cannot do that";
const STATE_TEXT: &str = "the call is not possible now";
const CLOSED_TEXT: &str = "the resource is closed";
const ABI_TEXT: &str = "the plugin and this client do not share an ABI";
const ARG_TEXT: &str = "the plugin was given an argument it does not take";
const PENDING_TEXT: &str = "the call is not done yet";

impl HostError {
  /// The refusal of `kind`, with the message of the host or the static text of
  /// the kind.
  fn new(kind: HostErrorKind, code: i32, message: String, text: &'static str) -> Self {
    let message = if message.is_empty() {
      Cow::Borrowed(text)
    } else {
      Cow::Owned(message)
    };
    Self {
      kind,
      code,
      message,
    }
  }

  /// A refusal of this SDK: no host call is behind it.
  fn own(kind: HostErrorKind, text: &'static str) -> Self {
    Self {
      kind,
      code: 0,
      message: Cow::Borrowed(text),
    }
  }

  /// ABI mismatch inside this SDK: no host call is behind it.
  pub(crate) fn abi() -> Self {
    Self::own(HostErrorKind::Abi, ABI_TEXT)
  }

  /// The context of the call is not the one of the host table.
  pub(crate) fn state() -> Self {
    Self::own(HostErrorKind::State, STATE_TEXT)
  }

  /// The kind of the caller, or another argument of the call, is not the one
  /// this ABI reads.
  #[cfg(feature = "host")]
  pub(crate) fn arg() -> Self {
    Self::own(HostErrorKind::Arg, ARG_TEXT)
  }

  /// The one mapping of a status of the host: `OK` answers `Ok(())`, and every
  /// other status answers the error of its kind.
  #[doc(hidden)]
  pub fn of(status: sys::Status, code: i32, message: String) -> Result<(), Self> {
    let (kind, text) = match status {
      sys::OK => return Ok(()),
      sys::ERR_NOT_ALLOWED => (HostErrorKind::NotAllowed, NOT_ALLOWED_TEXT),
      sys::ERR_NO_WINDOW => (HostErrorKind::NoWindow, NO_WINDOW_TEXT),
      sys::ERR_UNSUPPORTED => (HostErrorKind::Unsupported, UNSUPPORTED_TEXT),
      sys::ERR_STATE => (HostErrorKind::State, STATE_TEXT),
      sys::ERR_CLOSED => (HostErrorKind::Closed, CLOSED_TEXT),
      sys::ERR_ABI => (HostErrorKind::Abi, ABI_TEXT),
      sys::ERR_ARG => (HostErrorKind::Arg, ARG_TEXT),
      sys::PENDING => (HostErrorKind::Pending, PENDING_TEXT),
      // An unknown status is a bug of the host: its number and its message are
      // the text, so nothing of the answer is lost.
      other => {
        return Err(Self {
          kind: HostErrorKind::Status,
          code,
          message: Cow::Owned(format!("the host answered status {other}: {message}")),
        });
      }
    };
    Err(Self::new(kind, code, message, text))
  }

  #[cfg(feature = "host")]
  pub(crate) fn of_status(status: sys::Status) -> Result<(), Self> {
    Self::of(status, 0, String::new())
  }

  /// The error of a status a call path reads as a refusal, where `OK` is no
  /// answer of that path.
  pub(crate) fn failed(status: sys::Status) -> Self {
    match Self::of(status, 0, String::new()) {
      Err(error) => error,
      Ok(()) => Self::state(),
    }
  }

  /// The answer of a `call_take`, with the message and the code the host
  /// wrote into the slot.
  #[cfg(feature = "host")]
  pub(crate) fn of_result(result: &sys::CallResult) -> Result<(), Self> {
    let message = if result.message.data.is_null() || result.message.len == 0 {
      String::new()
    } else {
      // SAFETY: the host lends the bytes for the call, and they are UTF-8.
      let bytes = unsafe { from_raw_parts(result.message.data.cast::<u8>(), result.message.len) };
      String::from_utf8_lossy(bytes).into_owned()
    };
    Self::of(result.status, result.code, message)
  }

  /// The code of the host, where it gave one.
  #[must_use]
  pub fn code(&self) -> Option<i32> {
    (self.code != 0).then_some(self.code)
  }
}

impl fmt::Display for HostError {
  fn fmt(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
    out.write_str(&self.message)
  }
}

impl Error for HostError {}

impl From<HostError> for JsError {
  fn from(error: HostError) -> Self {
    let mut js = JsError::error(error.to_string());
    if let Some(code) = error.code() {
      js = js.with_code(code);
    }
    js
  }
}
