//! Shareable engine packages: a cache directory as `<name>.tar.zst` and
//! `<name>.sha256`. Every archive is unpacked and checked once before it is
//! published.

use std::{
  fs::{self, File},
  io::{self, BufReader, BufWriter, Write},
  path::{Component, Path, PathBuf},
};

use tar::{Builder, Header};
use zstd::stream::{Decoder, Encoder};

use crate::{
  Error, Meta, Result, Step,
  cache::{self, Engine, Stage},
};

/// A level that keeps the packaging of a gigabyte-sized engine quick.
const ZSTD_LEVEL: i32 = 3;

/// The two files a package is.
#[derive(Debug)]
pub struct Packed {
  pub archive: PathBuf,
  pub sha256: PathBuf,
}

/// The archive name of a build, `<ver>-<triple>-<mode>-<build_key>.tar.zst`.
pub fn archive_name(meta: &Meta) -> String {
  format!(
    "{}-{}-{}-{}.tar.zst",
    meta.version,
    meta.target.triple(),
    meta.mode,
    meta.build_key
  )
}

/// Packs a cache directory and verifies the archive by unpacking it again.
pub fn pack(engine: &Engine, out_dir: &Path) -> Result<Packed> {
  engine.check()?;
  let name = archive_name(&engine.meta);
  fs::create_dir_all(out_dir).map_err(pack_io)?;
  let stage = Stage::new(out_dir, Step::Pack)?;
  let archive = stage.path().join(&name);
  write_archive(engine, &archive)?;
  let digest = cache::digest_file(&archive).map_err(pack_io)?;
  let sha_name = format!("{name}.sha256");
  let sha_path = stage.path().join(&sha_name);
  fs::write(&sha_path, format!("{digest}  {name}\n")).map_err(pack_io)?;
  let check = stage.path().join("check");
  fs::create_dir(&check).map_err(pack_io)?;
  expand(&archive, &check).map_err(pack_io)?;
  Engine::open_at(&check, Step::Pack)?.check_at(Step::Pack)?;
  let dest = out_dir.join(&name);
  let dest_sha = out_dir.join(sha_name);
  fs::rename(&archive, &dest).map_err(pack_io)?;
  fs::rename(&sha_path, &dest_sha).map_err(pack_io)?;
  Ok(Packed {
    archive: dest,
    sha256: dest_sha,
  })
}

/// Unpacks a package into a directory.
pub fn unpack(archive: &Path, dir: &Path) -> Result<()> {
  fs::create_dir_all(dir).map_err(pack_io)?;
  expand(archive, dir).map_err(pack_io)
}

pub(crate) fn expand(archive: &Path, dir: &Path) -> io::Result<()> {
  let file = File::open(archive)?;
  let decoder = Decoder::new(BufReader::new(file))?;
  let mut tar = tar::Archive::new(decoder);
  tar.unpack(dir)
}

fn write_archive(engine: &Engine, path: &Path) -> Result<()> {
  let file = File::create(path).map_err(pack_io)?;
  let encoder = Encoder::new(BufWriter::new(file), ZSTD_LEVEL).map_err(pack_io)?;
  let mut builder = Builder::new(encoder);
  for (name, path) in file_li(&engine.dir)? {
    let size = fs::metadata(&path).map_err(pack_io)?.len();
    let mut header = Header::new_gnu();
    header.set_path(&name).map_err(pack_io)?;
    header.set_size(size);
    header.set_mode(0o644);
    header.set_mtime(0);
    header.set_uid(0);
    header.set_gid(0);
    header.set_cksum();
    let file = File::open(&path).map_err(pack_io)?;
    builder
      .append(&header, BufReader::new(file))
      .map_err(pack_io)?;
  }
  let encoder = builder.into_inner().map_err(pack_io)?;
  let mut out = encoder.finish().map_err(pack_io)?;
  out.flush().map_err(pack_io)
}

/// Every regular file of the directory, the relative name and the path,
/// sorted by name. A symbolic link is refused: a package holds files only.
fn file_li(dir: &Path) -> Result<Vec<(String, PathBuf)>> {
  let mut out = Vec::new();
  let mut stack = vec![dir.to_path_buf()];
  while let Some(at) = stack.pop() {
    for entry in fs::read_dir(&at).map_err(pack_io)? {
      let entry = entry.map_err(pack_io)?;
      let kind = entry.file_type().map_err(pack_io)?;
      let path = entry.path();
      if kind.is_dir() {
        stack.push(path);
      } else if kind.is_file() {
        let rel = path.strip_prefix(dir).map_err(|_| Error::Name {
          step: Step::Pack,
          name: path.to_string_lossy().into_owned().into_boxed_str(),
        })?;
        out.push((rel_name(rel)?, path));
      } else {
        return Err(Error::Name {
          step: Step::Pack,
          name: path.to_string_lossy().into_owned().into_boxed_str(),
        });
      }
    }
  }
  out.sort_unstable_by(|a, b| a.0.cmp(&b.0));
  Ok(out)
}

/// A relative path of normal components, written with `/` as tar wants.
fn rel_name(rel: &Path) -> Result<String> {
  let bad = || Error::Name {
    step: Step::Pack,
    name: rel.to_string_lossy().into_owned().into_boxed_str(),
  };
  let mut name = String::new();
  for part in rel.components() {
    let Component::Normal(part) = part else {
      return Err(bad());
    };
    let part = part.to_str().ok_or_else(bad)?;
    if !name.is_empty() {
      name.push('/');
    }
    name.push_str(part);
  }
  if name.is_empty() {
    Err(bad())
  } else {
    Ok(name)
  }
}

fn pack_io(err: io::Error) -> Error {
  Error::io(Step::Pack, err)
}
