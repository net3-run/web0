//! What is wrong with a grant, a rule of the config, or the directory of a
//! site.

use std::{error, fmt};

/// A name that is not in the capability vocabulary. A mistyped grant is
/// refused, never taken for a smaller one.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct UnknownName<'a>(pub &'a str);

impl fmt::Display for UnknownName<'_> {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    write!(f, "`{}` is not a capability", self.0)
  }
}

impl error::Error for UnknownName<'_> {}

/// What is wrong with one rule of the config.
#[derive(Debug, PartialEq, Eq)]
pub enum Why {
  /// The origin pattern: what the config wrote, and what is wrong with it.
  Origin {
    /// The pattern as the config has it.
    text: String,
    /// Why it is not an origin pattern.
    why: &'static str,
  },
  /// The origin of a rule is missing, as the C interface had it: there is no
  /// pattern to quote.
  NoOrigin,
  /// The origin of a rule is not UTF-8, as the C interface had it: there is
  /// no pattern to quote either.
  OriginBytes,
  /// A name in an allow list that the vocabulary does not have.
  Name(String),
  /// A name in an allow list whose bytes are not UTF-8, as the C interface
  /// had it.
  Bytes,
}

impl Why {
  pub(crate) fn origin(text: &str, why: &'static str) -> Self {
    Self::Origin {
      text: text.into(),
      why,
    }
  }
}

impl fmt::Display for Why {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    match self {
      Self::Origin { text, why } => {
        write!(f, "`{text}` is not an origin pattern: {why}")
      }
      Self::NoOrigin => write!(f, "the origin is missing"),
      Self::OriginBytes => write!(f, "the origin is not UTF-8"),
      Self::Name(name) => write!(f, "`{name}` is not a permission, a module or `*`"),
      Self::Bytes => write!(f, "a name of its allow list is not UTF-8"),
    }
  }
}

/// The reason a config is not taken: the rule, counted from one, and what is
/// wrong with it.
#[derive(Debug, PartialEq, Eq)]
pub struct PolicyError {
  /// The rule, counted from one.
  pub rule: usize,
  /// What is wrong with it.
  pub why: Why,
}

impl fmt::Display for PolicyError {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    write!(f, "rule {}: {}", self.rule, self.why)
  }
}

impl error::Error for PolicyError {}

/// The reason a directory is not a site.
#[derive(Debug, PartialEq, Eq)]
pub enum SiteError {
  /// The directory is not there, or a part of its path is not one.
  Missing,
  /// It is there, and it is not a directory.
  NotDir,
  /// Its name is not text.
  Text,
}

impl SiteError {
  /// The reason as a text the client keeps: what the C interface hands back.
  pub fn text(&self) -> &'static str {
    match self {
      Self::Missing => "it is not there",
      Self::NotDir => "it is not a directory",
      Self::Text => "its name is not UTF-8",
    }
  }
}

impl fmt::Display for SiteError {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    f.write_str(self.text())
  }
}

impl error::Error for SiteError {}
