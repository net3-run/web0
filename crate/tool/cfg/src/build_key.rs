use std::iter::from_fn;

use sha2::{Digest, Sha256};

use crate::{
  error::{Error, Result},
  table,
  target::{Os, Target},
};

/// The digits of a build key that come out of the digest, two per byte.
const HASH_LEN: usize = 12;

/// The bytes of the digest the digits cover.
const DIGEST_LEN: usize = HASH_LEN / 2;

const HEX: &[u8; 16] = b"0123456789abcdef";

/// A name is a bit of a `Mask` and an index in a `u8`: the generator refuses
/// a table of more than 128 names, this guards a hand edit of `table.rs`.
const _: () = assert!(table::NAME_LI.len() <= table::Mask::BITS as usize);

/// A digit is half a byte: a length of an odd number would drop one.
const _: () = assert!(HASH_LEN % 2 == 0);

/// The set bits of a mask, from the lowest.
fn bit_li(mut mask: table::Mask) -> impl Iterator<Item = usize> {
  from_fn(move || {
    if mask == 0 {
      return None;
    }
    let at = mask.trailing_zeros() as usize;
    // Clearing the lowest bit walks the set bits only.
    mask &= mask - 1;
    Some(at)
  })
}

/// What a bit reaches in the table.
fn reach(at: usize) -> table::Mask {
  let from = table::OFF_LI[at] as usize;
  let mut mask = 0;
  for &dep in &table::DEP_LI[from..table::OFF_LI[at + 1] as usize] {
    mask |= 1 << dep;
  }
  mask
}

/// The bits of a list of names, the name outside of the table an error.
pub fn mask_of<'a>(name_li: impl IntoIterator<Item = &'a str>) -> Result<table::Mask> {
  let mut mask = 0;
  for name in name_li {
    let at = table::IDX
      .get(name)
      .ok_or_else(|| Error::Feature(name.into()))?;
    mask |= 1 << at;
  }
  Ok(mask)
}

/// The set closed over the table: a preset brings its members in, a feature
/// what it implies, until nothing new comes.
fn expand(mask: table::Mask) -> table::Mask {
  let mut mask = mask;
  let mut done = 0;
  // A round walks what the one before reached: the implications are a
  // short chain, a round is one scan of the new bits.
  while mask != done {
    let round = mask & !done;
    done |= mask;
    for at in bit_li(round) {
      mask |= reach(at);
    }
  }
  mask
}

/// The names of a set, in the order of the table.
pub fn name_li(mask: table::Mask) -> impl Iterator<Item = &'static str> {
  bit_li(mask).filter_map(|at| table::NAME_LI.get(at).copied())
}

/// The set of a list of names with the presets and the implications of the
/// table applied: what a build of those names turns on.
pub fn close<'a>(name_li: impl IntoIterator<Item = &'a str>) -> Result<table::Mask> {
  Ok(expand(mask_of(name_li)?))
}

/// What iOS refuses in a set, the set closed over the table first: an
/// implication that names the JIT is refused the same way.
fn ban(target: Target, given: table::Mask) -> Result<()> {
  if target.os() != Os::Ios {
    return Ok(());
  }
  if let Some(at) = bit_li(expand(given) & table::IOS_BAN).next() {
    return Err(Error::Ban {
      target,
      feature: table::NAME_LI[at].into(),
    });
  }
  Ok(())
}

/// Whether a target builds a list of names: every name is in the table and
/// the target refuses no feature the set reaches.
pub fn check<'a>(target: Target, feature_li: impl IntoIterator<Item = &'a str>) -> Result<()> {
  ban(target, mask_of(feature_li)?)
}

/// The key of a build: `<chromium_ver>-<triple>-<sha256_12>`. The digest
/// covers the names given, the presets and the flag of the host app left
/// out, deduplicated, sorted and joined by commas. The set comes in closed:
/// the caller expands the presets and the implications first, as
/// [`crate::manifest::Manifest::build_key`] and the scripts do, so a preset
/// contributes its members while the preset names themselves stay out. What
/// iOS refuses is an error there, and a feature reached through an
/// implication counts once it is in the set.
pub fn build_key<'a>(
  ver: &str,
  target: Target,
  feature_li: impl IntoIterator<Item = &'a str>,
) -> Result<String> {
  let given = mask_of(feature_li)?;
  ban(target, given)?;
  // The bits to hash, sorted by name: on the stack, no name is copied.
  let mut idx_buf = [0u8; table::NAME_LI.len()];
  let mut len = 0;
  for at in bit_li(given & !table::SKIP) {
    idx_buf[len] = at as u8;
    len += 1;
  }
  idx_buf[..len]
    .sort_unstable_by(|&a, &b| table::NAME_LI[a as usize].cmp(table::NAME_LI[b as usize]));
  let mut hasher = Sha256::new();
  for (idx, &at) in idx_buf[..len].iter().enumerate() {
    if idx > 0 {
      hasher.update(b",");
    }
    hasher.update(table::NAME_LI[at as usize].as_bytes());
  }
  let digest = hasher.finalize();
  let mut key = String::with_capacity(ver.len() + target.triple().len() + HASH_LEN + 2);
  key += ver;
  key.push('-');
  key += target.triple();
  key.push('-');
  for &byte in &digest[..DIGEST_LEN] {
    let byte = byte as usize;
    key.push(HEX[byte >> 4] as char);
    key.push(HEX[byte & 0xf] as char);
  }
  Ok(key)
}
