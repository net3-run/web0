use std::{io, result::Result as StdResult, string::FromUtf8Error};

use thiserror::Error;

pub type Result<T> = StdResult<T, Error>;

/// The exit code of the binary on a wrong use of it, or a script it cannot read.
pub const EXIT_USAGE: i32 = 2;

/// The exit code of the binary when nothing answers where the debugger is.
pub const EXIT_CONNECT: i32 = 3;

/// The exit code of the binary when a step of a script failed, or the page
/// threw.
pub const EXIT_FAIL: i32 = 4;

#[derive(Debug, Error)]
pub enum Error {
  #[error("usage: {0}")]
  Usage(Box<str>),
  /// The script of a visual test, or its reading.
  #[error("script: {0}")]
  Spec(Box<str>),
  /// Nothing answers where the debugger should be.
  #[error("cannot connect: {0}")]
  Connect(Box<str>),
  #[error(transparent)]
  Io(#[from] io::Error),
  /// The debugger is not the WebSocket of RFC 6455, or not the protocol.
  #[error("not RFC 6455: {0}")]
  Ws(Box<str>),
  #[error(transparent)]
  Json(#[from] sonic_rs::Error),
  #[error(transparent)]
  Utf8(#[from] FromUtf8Error),
  #[error(transparent)]
  Base64(#[from] base64::DecodeError),
  #[error(transparent)]
  Png(#[from] image::ImageError),
  /// The debugger refused a command, with the `error` of its reply.
  #[error("{method} is refused: {message}")]
  Refused { method: Box<str>, message: Box<str> },
  /// An evaluation threw in the page.
  #[error("the page threw: {0}")]
  Throw(Box<str>),
  #[error("the debugger closed the connection")]
  Closed,
  #[error("{0} did not come within {1} ms")]
  Timeout(Box<str>, u64),
}

impl Error {
  /// The exit code of the binary: a wrong use or a broken script, nothing to
  /// connect to, a step that failed. Everything else is 1.
  pub fn code(&self) -> i32 {
    match self {
      Self::Usage(_) | Self::Spec(_) => EXIT_USAGE,
      Self::Connect(_) => EXIT_CONNECT,
      Self::Throw(_) => EXIT_FAIL,
      _ => 1,
    }
  }
}
