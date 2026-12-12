//! The pages of an application in a directory, served as one site.
//!
//! A path of the site names a file in its directory: the segments of the path
//! are percent-decoded, checked one by one, and joined to the root. What the
//! file system resolves that to is served only while it is inside the root, so
//! a name that goes up and a symbolic link that leads out are both refused. A
//! directory answers with its `index.html` where the path ends with a slash,
//! and asks for the slash where it does not. Nothing is listed, and nothing is
//! written.
//!
//! ```
//! use web0_core::{Answer, Site};
//!
//! let root = std::env::temp_dir().join("web0_site_doc");
//! std::fs::create_dir_all(root.join("sub")).expect("a directory");
//! std::fs::write(root.join("index.html"), "<!doctype html>").expect("a file");
//! std::fs::write(root.join("sub").join("index.html"), "<!doctype html>").expect("a file");
//!
//! let site = Site::new(&root)?;
//! assert!(matches!(site.read("/"), Answer::File { mime: "text/html", .. }));
//! assert!(matches!(site.read("/sub"), Answer::Dir));
//! assert!(matches!(site.read("/../secret"), Answer::Missing { denied: true, .. }));
//! # std::fs::remove_dir_all(&root).expect("the end of the example");
//! # Ok::<(), web0_core::SiteError>(())
//! ```

use std::{
  borrow::Cow,
  fs::{self, File},
  io::{self, Read},
  path::{Path, PathBuf},
};

use crate::{error::SiteError, mime};

/// What a directory answers with when the path ends with a slash.
const INDEX: &str = "index.html";

/// The directory of the pages of an application, and the one rule of what it
/// serves.
#[derive(Debug)]
pub struct Site {
  root: PathBuf,
}

/// What a path of the site comes to.
#[derive(Debug)]
pub enum Answer {
  /// A file: its type, the encoding where the type has one, and its bytes.
  File {
    mime: &'static str,
    charset: Option<&'static str>,
    bytes: Vec<u8>,
  },
  /// A directory asked for without the slash that ends it: the answer is a
  /// redirect to the same path with the slash.
  Dir,
  /// Nothing to give, and why. `denied` tells a path the site refused from one
  /// that is not there: the first is a fault of the page or of the site, the
  /// second is business as usual.
  Missing { why: &'static str, denied: bool },
}

/// What a path of the site names, with the open file where it is one: the
/// file system resolved the path once, and the handle is read from there.
enum Target {
  File { at: PathBuf, file: File, len: u64 },
  Dir,
}

impl Site {
  /// The site of `root`. The file system resolves the root once, here: every
  /// path under it is checked against what this gives.
  pub fn new(root: impl AsRef<Path>) -> Result<Self, SiteError> {
    let root = fs::canonicalize(root.as_ref()).map_err(|_| SiteError::Missing)?;
    if !root.is_dir() {
      return Err(SiteError::NotDir);
    }
    Ok(Self { root })
  }

  /// The root the site serves from.
  pub fn root(&self) -> &Path {
    &self.root
  }

  /// What `path` names, `path` being the encoded path of a URL of the site.
  pub fn read(&self, path: &str) -> Answer {
    match self.target(path) {
      Ok(Target::File { at, mut file, len }) => {
        let mut bytes = Vec::with_capacity(usize::try_from(len).unwrap_or(0));
        match file.read_to_end(&mut bytes) {
          Ok(_) => {
            let (mime, charset) = mime::of(&at);
            Answer::File {
              mime,
              charset,
              bytes,
            }
          }
          Err(error) => missing(error),
        }
      }
      Ok(Target::Dir) => Answer::Dir,
      Err(answer) => answer,
    }
  }

  /// What a path names where the site may serve it, or the answer for a path
  /// it may not.
  fn target(&self, path: &str) -> Result<Target, Answer> {
    let mut at = self.root.clone();
    for segment in path.split('/').filter(|segment| !segment.is_empty()) {
      at.push(name_of(segment)?.as_ref());
    }
    let (at, file, meta) = self.open(&at)?;
    if !meta.is_dir() {
      if path.ends_with('/') {
        return Err(not_there("it is not a directory"));
      }
      return Ok(Target::File {
        at,
        file,
        len: meta.len(),
      });
    }
    drop(file);
    if !path.ends_with('/') {
      return Ok(Target::Dir);
    }
    let (index, file, meta) = self.open(&at.join(INDEX))?;
    if !meta.is_file() {
      return Err(not_there("it is not a file"));
    }
    Ok(Target::File {
      at: index,
      file,
      len: meta.len(),
    })
  }

  /// The file `at` names, resolved once, and what the file system says of it.
  /// A symbolic link is followed: one that leads out of the site is refused.
  fn open(&self, at: &Path) -> Result<(PathBuf, File, fs::Metadata), Answer> {
    let at = fs::canonicalize(at).map_err(missing)?;
    if !at.starts_with(&self.root) {
      return Err(refused("it is outside the site"));
    }
    let file = File::open(&at).map_err(missing)?;
    let meta = file.metadata().map_err(missing)?;
    Ok((at, file, meta))
  }
}

/// The name a segment of a path stands for, decoded.
fn name_of(segment: &str) -> Result<Cow<'_, str>, Answer> {
  let name = if segment.contains('%') {
    let bytes = percent_decode(segment);
    match String::from_utf8(bytes) {
      Ok(name) => Cow::Owned(name),
      Err(_) => return Err(refused("it is not UTF-8")),
    }
  } else {
    Cow::Borrowed(segment)
  };
  if name == "." || name == ".." {
    return Err(refused("it goes up from the site"));
  }
  if !is_name(&name) {
    return Err(refused("it is not a name the site serves"));
  }
  Ok(name)
}

/// Whether a name is one the site serves: no separator of a platform, no
/// character one of the five file systems does not take, and no control
/// character. The rule is the same on all of them, so that a name is served
/// or refused for the same reason wherever the client runs.
fn is_name(name: &str) -> bool {
  name
    .bytes()
    .all(|byte| byte >= b' ' && byte != 0x7f && !b"/\\<>:\"|?*".contains(&byte))
}

/// The bytes of a percent-encoded segment. An escape that is not one is kept
/// as it is, as the URL parser leaves it.
fn percent_decode(segment: &str) -> Vec<u8> {
  let text = segment.as_bytes();
  let mut bytes = Vec::with_capacity(text.len());
  let mut at = 0;
  while let Some(&byte) = text.get(at) {
    match (byte, hex(text.get(at + 1)), hex(text.get(at + 2))) {
      (b'%', Some(high), Some(low)) => {
        bytes.push(high << 4 | low);
        at += 3;
      }
      _ => {
        bytes.push(byte);
        at += 1;
      }
    }
  }
  bytes
}

/// The value of a hexadecimal digit, or nothing.
fn hex(digit: Option<&u8>) -> Option<u8> {
  match digit? {
    digit @ b'0'..=b'9' => Some(digit - b'0'),
    digit @ b'a'..=b'f' => Some(digit - b'a' + 10),
    digit @ b'A'..=b'F' => Some(digit - b'A' + 10),
    _ => None,
  }
}

/// The answer for a path the file system did not give.
fn missing(error: io::Error) -> Answer {
  match error.kind() {
    io::ErrorKind::NotFound | io::ErrorKind::NotADirectory => not_there("it is not there"),
    _ => not_there("it cannot be read"),
  }
}

/// The answer for a path that is not there, or that the file system cannot
/// open: nothing the page did wrong.
fn not_there(why: &'static str) -> Answer {
  Answer::Missing { why, denied: false }
}

/// The answer for a path the site does not serve: a fault of the page, or of
/// the site that wrote it.
fn refused(why: &'static str) -> Answer {
  Answer::Missing { why, denied: true }
}
