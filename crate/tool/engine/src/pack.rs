//! Shareable engine packages: a cache directory as `<name>.tar.zst` and
//! `<name>.sha256`. A package is written and hashed in one pass, then decoded
//! once in memory to check every file before it is published.

use std::{
  fs::{self, File},
  io::{self, BufReader, BufWriter, Read, Write},
  path::{Component, Path, PathBuf},
};

use sha2::{Digest, Sha256};
use tar::{Archive, Builder, Entry, Header};
use zstd::stream::{Decoder, Encoder};

use crate::{
  Error, Meta, Result, Step,
  cache::{self, Engine, FileMeta, META, Stage},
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

/// Packs a cache directory: the archive is hashed while it is written, then
/// decoded once in memory to check every file against `engine_meta.nt`.
pub fn pack(engine: &Engine, out_dir: &Path) -> Result<Packed> {
  engine.check()?;
  let name = archive_name(&engine.meta);
  fs::create_dir_all(out_dir).map_err(pack_io)?;
  let stage = Stage::new(out_dir, Step::Pack)?;
  let archive = stage.path().join(&name);
  let digest = write_archive(engine, &archive)?;
  let file = File::open(&archive).map_err(pack_io)?;
  let decoder = Decoder::new(file).map_err(pack_io)?;
  expand(decoder, None, &engine.dir, Step::Pack)?;
  let sha_name = format!("{name}.sha256");
  let sha_path = stage.path().join(&sha_name);
  fs::write(&sha_path, format!("{digest}  {name}\n")).map_err(pack_io)?;
  let dest = out_dir.join(&name);
  let dest_sha = out_dir.join(sha_name);
  fs::rename(&archive, &dest).map_err(pack_io)?;
  fs::rename(&sha_path, &dest_sha).map_err(pack_io)?;
  Ok(Packed {
    archive: dest,
    sha256: dest_sha,
  })
}

/// Unpacks a package into a directory, checked against its manifest.
pub fn unpack(archive: &Path, dir: &Path) -> Result<()> {
  fs::create_dir_all(dir).map_err(pack_io)?;
  let file = File::open(archive).map_err(pack_io)?;
  let decoder = Decoder::new(file).map_err(pack_io)?;
  expand(decoder, Some(dir), dir, Step::Pack)?;
  Ok(())
}

/// Reads a decompressed tar stream: refuses anything that is not a plain
/// file, writes the files into `dest` when it is given, digests them while
/// they pass, and checks the lot against the `engine_meta.nt` it carries.
/// `at` names the directory a failure speaks of.
pub(crate) fn expand<R: Read>(
  input: R,
  dest: Option<&Path>,
  at: &Path,
  step: Step,
) -> Result<Meta> {
  let mut tar = Archive::new(input);
  let mut file_li = Vec::new();
  let mut meta = None;
  for entry in tar.entries().map_err(|err| Error::io(step, err))? {
    let mut entry = entry.map_err(|err| Error::io(step, err))?;
    let name = entry_name(&entry, step)?;
    if !entry.header().entry_type().is_file() {
      return Err(Error::Name {
        step,
        name: name.into_boxed_str(),
      });
    }
    if name == META {
      if meta.is_some() {
        return Err(Error::Name {
          step,
          name: name.into_boxed_str(),
        });
      }
      let mut text = String::new();
      entry
        .read_to_string(&mut text)
        .map_err(|err| Error::io(step, err))?;
      meta = Some(Meta::parse(&text, step)?);
      if let Some(dir) = dest {
        fs::write(dir.join(META), &text).map_err(|err| Error::io(step, err))?;
      }
      continue;
    }
    let sha256 = match dest {
      Some(dir) => write_entry(&mut entry, &name, dir, step)?,
      None => {
        cache::copy_digest(&mut entry, &mut io::sink())
          .map_err(|err| Error::io(step, err))?
          .1
      }
    };
    file_li.push(FileMeta { name, sha256 });
  }
  let meta = meta.ok_or_else(|| Error::Missing {
    step,
    dir: at.into(),
    lack: META.into(),
  })?;
  meta.cover(file_li, at, step)?;
  Ok(meta)
}

/// Writes the archive, digesting the compressed bytes on their way out.
fn write_archive(engine: &Engine, path: &Path) -> Result<String> {
  let file = File::create(path).map_err(pack_io)?;
  let out = HashWriter::new(BufWriter::with_capacity(cache::COPY_BUF, file));
  let mut encoder = Encoder::new(out, ZSTD_LEVEL).map_err(pack_io)?;
  encoder
    .multithread(cache::core_n() as u32)
    .map_err(pack_io)?;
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
      .append(&header, BufReader::with_capacity(cache::COPY_BUF, file))
      .map_err(pack_io)?;
  }
  let encoder = builder.into_inner().map_err(pack_io)?;
  let mut out = encoder.finish().map_err(pack_io)?;
  out.flush().map_err(pack_io)?;
  Ok(out.digest())
}

/// A writer that digests every byte it forwards.
struct HashWriter<W> {
  inner: W,
  hash: Sha256,
}

impl<W> HashWriter<W> {
  fn new(inner: W) -> Self {
    Self {
      inner,
      hash: Sha256::new(),
    }
  }

  fn digest(self) -> String {
    cache::hex(&self.hash.finalize())
  }
}

impl<W: Write> Write for HashWriter<W> {
  fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
    let wrote = self.inner.write(buf)?;
    self.hash.update(&buf[..wrote]);
    Ok(wrote)
  }

  fn write_all(&mut self, buf: &[u8]) -> io::Result<()> {
    self.inner.write_all(buf)?;
    self.hash.update(buf);
    Ok(())
  }

  fn flush(&mut self) -> io::Result<()> {
    self.inner.flush()
  }
}

/// The name of an archive entry: a plain file name of the directory, nothing
/// that could leave it.
fn entry_name<R: Read>(entry: &Entry<'_, R>, step: Step) -> Result<String> {
  let path = entry.path().map_err(|_| Error::Name {
    step,
    name: String::from_utf8_lossy(&entry.path_bytes())
      .into_owned()
      .into_boxed_str(),
  })?;
  match path.to_str() {
    Some(name) if cache::plain(name) => Ok(name.into()),
    _ => Err(Error::Name {
      step,
      name: path.to_string_lossy().into_owned().into_boxed_str(),
    }),
  }
}

fn write_entry<R: Read>(
  entry: &mut Entry<'_, R>,
  name: &str,
  dir: &Path,
  step: Step,
) -> Result<String> {
  let file = File::create(dir.join(name)).map_err(|err| Error::io(step, err))?;
  let mut out = BufWriter::with_capacity(cache::COPY_BUF, file);
  let (_, sha256) = cache::copy_digest(entry, &mut out).map_err(|err| Error::io(step, err))?;
  out.flush().map_err(|err| Error::io(step, err))?;
  Ok(sha256)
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
