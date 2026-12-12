//! What keeps a directory from being the site of an application.

use std::{error, fmt};

/// The reason a directory is not a site.
#[derive(Debug, PartialEq, Eq)]
pub enum Error {
  /// The directory is not there, or a part of its path is not one.
  Missing,
  /// It is there, and it is not a directory.
  NotDir,
  /// Its name is not text.
  Text,
}

impl Error {
  /// The reason as a text the client keeps: what the C interface hands back.
  pub fn text(&self) -> &'static str {
    match self {
      Self::Missing => "it is not there",
      Self::NotDir => "it is not a directory",
      Self::Text => "its name is not UTF-8",
    }
  }
}

impl fmt::Display for Error {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    f.write_str(self.text())
  }
}

impl error::Error for Error {}
