//! The skip of a set whose inputs did not change. The `icon-cache.json` beside
//! the outputs holds the key of every set written there, and a set is skipped
//! when the cache holds its key and every file of it is still in place.

use std::{
  collections::BTreeMap,
  fs,
  path::{Path, PathBuf},
};

use sha2::{Digest, Sha256};

use crate::{
  error::Result,
  svg::{Logo, Look},
};

/// The name of the cache file in the output directory.
const CACHE: &str = "icon-cache.json";

/// Bumped when the rendering or the file layout changes, so that an old cache
/// does not hide the new output.
const FORMAT: u16 = 4;

/// The keys of the sets written into one directory.
pub(crate) struct Cache {
  path: PathBuf,
  map: BTreeMap<String, String>,
}

impl Cache {
  /// Reads the cache of `dir`, empty when there is none or it is broken.
  pub(crate) fn load(dir: &Path) -> Self {
    let path = dir.join(CACHE);
    let map = fs::read_to_string(&path)
      .ok()
      .and_then(|text| sonic_rs::from_str(&text).ok())
      .unwrap_or_default();
    Self { path, map }
  }

  /// Whether the cache holds the key of `name` and every file of the set is
  /// still in place: one deleted file draws the set again.
  pub(crate) fn fresh(&self, name: &str, key: &str, file_li: &[PathBuf]) -> bool {
    self.map.get(name).is_some_and(|old| old == key) && file_li.iter().all(|path| path.is_file())
  }

  /// Records the key of a set and writes the cache file beside the outputs.
  pub(crate) fn keep(&mut self, name: &str, key: &str) -> Result<()> {
    self.map.insert(name.into(), key.into());
    let text = sonic_rs::to_string_pretty(&self.map)?;
    if let Some(parent) = self.path.parent() {
      fs::create_dir_all(parent)?;
    }
    fs::write(&self.path, text)?;
    Ok(())
  }
}

/// The key of a set: a digest of the format and of every part the set depends
/// on.
pub(crate) fn key(part_li: &[&[u8]]) -> String {
  let mut hasher = Sha256::new();
  hasher.update(FORMAT.to_le_bytes());
  for part in part_li {
    hasher.update(part);
  }
  hex(&hasher.finalize())
}

/// The key of a set out of a logo: its text, the fonts it draws with, the look
/// and the set.
pub(crate) fn logo_key(logo: &Logo, look: Look, tag: &[u8]) -> String {
  key(&[
    logo.digest().as_bytes(),
    logo.font_digest(),
    &look.key(),
    tag,
  ])
}

/// Writes a file under `dir`, the directories above it as needed.
pub(crate) fn write(dir: &Path, name: &str, bytes: &[u8]) -> Result<PathBuf> {
  let path = dir.join(name);
  if let Some(parent) = path.parent() {
    fs::create_dir_all(parent)?;
  }
  fs::write(&path, bytes)?;
  Ok(path)
}

/// A digest as lowercase hex.
pub(crate) fn hex(data: &[u8]) -> String {
  const DIGIT: &[u8; 16] = b"0123456789abcdef";
  let mut out = String::with_capacity(data.len() * 2);
  for &byte in data {
    out.push(DIGIT[(byte >> 4) as usize] as char);
    out.push(DIGIT[(byte & 0xf) as usize] as char);
  }
  out
}
