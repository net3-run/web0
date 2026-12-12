//! The local cache of engine builds: `<root>/<version>/<triple>/<mode>/<key>/`.
//! A cache directory holds the library or archive, the header, the runtime
//! data and `engine_meta.nt`, which lists every file with its SHA-256.

use std::{
  env,
  fs::{self, File},
  io::{self, Read, Write},
  path::{Component, Path, PathBuf},
  process,
  sync::atomic::{AtomicU64, Ordering},
};

use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use web0_cfg::target::Target;

use crate::{Error, Mode, Request, Result, Step, target_de};

/// The metadata of a cache directory.
pub const META: &str = "engine_meta.nt";
pub const HEADER: &str = "web0_engine.h";
pub const PAK: &str = "web0.pak";
pub const ICU: &str = "icudtl.dat";
pub const LINK_FLAG: &str = "link_flag.json";
/// The prefix of the V8 snapshot, whose name depends on the platform and the
/// CPU (`v8_context_snapshot.arm64.bin` on macOS arm64).
pub const SNAPSHOT: &str = "v8_context_snapshot";
pub const SNAPSHOT_BLOB: &str = "snapshot_blob.bin";

/// The root of the cache, `WEB0_CACHE_DIR` or `~/.cache/web0/engine`.
pub const CACHE_ENV: &str = "WEB0_CACHE_DIR";
/// An engine directory used as it is, `--engine-dir` or this variable.
pub const ENGINE_ENV: &str = "WEB0_ENGINE_DIR";

/// The scratch directory under the cache root.
const TMP: &str = ".tmp";
const DIGEST_LEN: usize = 64;
const COPY_BUF: usize = 1 << 18;

/// One file of a cache directory.
#[derive(Clone, Debug, Deserialize, PartialEq, Eq, Serialize)]
pub struct FileMeta {
  pub name: String,
  pub sha256: String,
}

/// `engine_meta.nt`.
#[derive(Clone, Debug, Deserialize, PartialEq, Eq)]
pub struct Meta {
  pub version: String,
  #[serde(deserialize_with = "target_de")]
  pub target: Target,
  pub mode: Mode,
  pub build_key: String,
  pub file_li: Vec<FileMeta>,
}

/// The cache root: `WEB0_CACHE_DIR`, else `~/.cache/web0/engine`.
pub fn root() -> Result<PathBuf> {
  if let Some(dir) = env::var_os(CACHE_ENV).filter(|dir| !dir.is_empty()) {
    return Ok(PathBuf::from(dir));
  }
  Ok(
    env::home_dir()
      .ok_or(Error::Home)?
      .join(".cache/web0/engine"),
  )
}

/// The cache directory of a request.
pub fn dir(root: &Path, req: &Request) -> PathBuf {
  root
    .join(req.ver)
    .join(req.target.triple())
    .join(req.mode.name())
    .join(req.build_key)
}

/// A cache hit: the directory is complete enough to use, without hashing the
/// files again.
pub fn find(root: &Path, req: &Request) -> Result<Option<Engine>> {
  let dir = dir(root, req);
  if !dir.is_dir() {
    return Ok(None);
  }
  let engine = Engine::open(&dir)?;
  engine.verify(req)?;
  engine.present()?;
  Ok(Some(engine))
}

/// An engine directory taken as it is: `--engine-dir` or `WEB0_ENGINE_DIR`.
/// The files are checked in place, not copied.
pub fn adopt(dir: &Path, req: &Request) -> Result<Engine> {
  if !dir.is_dir() {
    return Err(Error::NoDir {
      step: Step::Cache,
      dir: dir.into(),
    });
  }
  let engine = Engine::open(dir)?;
  engine.verify(req)?;
  engine.check()?;
  Ok(engine)
}

impl Meta {
  fn read_at(dir: &Path, step: Step) -> Result<Self> {
    let path = dir.join(META);
    if !path.is_file() {
      return Err(Error::Missing {
        step,
        dir: dir.into(),
        lack: META.into(),
      });
    }
    let text = fs::read_to_string(&path).map_err(|err| Error::io(step, err))?;
    let meta: Self = serde_nt::from_str(&text).map_err(|source| Error::Nt {
      step,
      name: META.into(),
      source,
    })?;
    for file in &meta.file_li {
      if !plain(&file.name) {
        return Err(Error::Name {
          step,
          name: file.name.clone().into_boxed_str(),
        });
      }
      if !hex_ok(&file.sha256) {
        return Err(Error::Name {
          step,
          name: file.sha256.clone().into_boxed_str(),
        });
      }
    }
    Ok(meta)
  }

  pub(crate) fn write_at(&self, dir: &Path, step: Step) -> Result<()> {
    #[derive(Serialize)]
    struct FileOut<'a> {
      name: &'a str,
      sha256: &'a str,
    }
    #[derive(Serialize)]
    struct MetaOut<'a> {
      version: &'a str,
      target: &'a str,
      mode: Mode,
      build_key: &'a str,
      file_li: Vec<FileOut<'a>>,
    }
    let out = MetaOut {
      version: &self.version,
      target: self.target.triple(),
      mode: self.mode,
      build_key: &self.build_key,
      file_li: self
        .file_li
        .iter()
        .map(|file| FileOut {
          name: &file.name,
          sha256: &file.sha256,
        })
        .collect(),
    };
    let text = serde_nt::to_string(&out).map_err(|source| Error::Nt {
      step,
      name: META.into(),
      source,
    })?;
    fs::write(dir.join(META), text).map_err(|err| Error::io(step, err))
  }

  /// Writes `engine_meta.nt` into `dir`.
  pub fn write(&self, dir: &Path) -> Result<()> {
    self.write_at(dir, Step::Cache)
  }

  /// The library or archive of this build.
  pub fn lib_name(&self) -> &'static str {
    self.mode.lib_name(self.target)
  }

  pub fn has(&self, name: &str) -> bool {
    self.file_li.iter().any(|file| file.name == name)
  }

  fn scan(&self, dir: &Path, step: Step, is_hash: bool) -> Result<()> {
    let mut lack = Vec::new();
    for file in &self.file_li {
      let path = dir.join(&file.name);
      if !path.is_file() {
        lack.push(file.name.as_str());
        continue;
      }
      if is_hash {
        let got = digest_file(&path).map_err(|err| Error::io(step, err))?;
        if got != file.sha256 {
          return Err(Error::Hash {
            step,
            name: file.name.clone().into_boxed_str(),
            want: file.sha256.clone().into_boxed_str(),
            got: got.into_boxed_str(),
          });
        }
      }
    }
    let lib = self.lib_name();
    for name in [lib, HEADER, PAK, ICU] {
      if !self.has(name) {
        lack.push(name);
      }
    }
    if self.mode == Mode::Static && !self.has(LINK_FLAG) {
      lack.push(LINK_FLAG);
    }
    if lack.is_empty() {
      return Ok(());
    }
    lack.sort_unstable();
    lack.dedup();
    Err(Error::Missing {
      step,
      dir: dir.into(),
      lack: lack.join(", ").into_boxed_str(),
    })
  }

  /// Every listed file exists and matches its digest, and the files a build
  /// always has are listed.
  pub fn check_at(&self, dir: &Path, step: Step) -> Result<()> {
    self.scan(dir, step, true)
  }

  /// Every listed file exists, without hashing. A cache hit takes this path.
  pub fn present_at(&self, dir: &Path, step: Step) -> Result<()> {
    self.scan(dir, step, false)
  }
}

/// An engine build in a directory.
#[derive(Debug)]
pub struct Engine {
  pub dir: PathBuf,
  pub meta: Meta,
}

impl Engine {
  pub(crate) fn open_at(dir: &Path, step: Step) -> Result<Self> {
    Ok(Self {
      dir: dir.into(),
      meta: Meta::read_at(dir, step)?,
    })
  }

  pub fn open(dir: &Path) -> Result<Self> {
    Self::open_at(dir, Step::Cache)
  }

  pub(crate) fn verify_at(&self, req: &Request, step: Step) -> Result<()> {
    let meta = &self.meta;
    if meta.version == req.ver
      && meta.target == req.target
      && meta.mode == req.mode
      && meta.build_key == req.build_key
    {
      return Ok(());
    }
    Err(Error::Wrong {
      step,
      dir: self.dir.clone(),
      got: format!(
        "{}/{}/{} for {}",
        meta.version, meta.target, meta.mode, meta.build_key
      )
      .into_boxed_str(),
      want: format!(
        "{}/{}/{} for {}",
        req.ver, req.target, req.mode, req.build_key
      )
      .into_boxed_str(),
    })
  }

  /// Whether the build is the one the request names.
  pub fn verify(&self, req: &Request) -> Result<()> {
    self.verify_at(req, Step::Cache)
  }

  pub(crate) fn check_at(&self, step: Step) -> Result<()> {
    self.meta.check_at(&self.dir, step)
  }

  /// Every listed file matches its digest.
  pub fn check(&self) -> Result<()> {
    self.check_at(Step::Cache)
  }

  pub(crate) fn present_at(&self, step: Step) -> Result<()> {
    self.meta.present_at(&self.dir, step)
  }

  /// Every listed file exists, without hashing.
  pub fn present(&self) -> Result<()> {
    self.present_at(Step::Cache)
  }

  pub fn path(&self, name: &str) -> PathBuf {
    self.dir.join(name)
  }

  /// The library or archive the build mode names.
  pub fn lib(&self) -> PathBuf {
    self.dir.join(self.meta.lib_name())
  }
}

/// A name that stays inside the directory it is joined to.
pub(crate) fn plain(name: &str) -> bool {
  let mut comp_li = Path::new(name).components();
  !name.contains('\\')
    && matches!(comp_li.next(), Some(Component::Normal(_)))
    && comp_li.next().is_none()
}

/// A SHA-256 digest as the lowercase hex of 64 digits.
pub(crate) fn hex_ok(text: &str) -> bool {
  text.len() == DIGEST_LEN
    && text
      .bytes()
      .all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f'))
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

/// Copies `from` to `to` and digests the bytes in the same pass.
pub(crate) fn copy_digest(from: &mut impl Read, to: &mut impl Write) -> io::Result<(u64, String)> {
  let mut buf = vec![0u8; COPY_BUF];
  let mut hasher = Sha256::new();
  let mut len = 0u64;
  loop {
    let read = from.read(&mut buf)?;
    if read == 0 {
      return Ok((len, hex(&hasher.finalize())));
    }
    to.write_all(&buf[..read])?;
    hasher.update(&buf[..read]);
    len += read as u64;
  }
}

/// The SHA-256 of a file as lowercase hex.
pub(crate) fn digest_file(path: &Path) -> io::Result<String> {
  let mut file = File::open(path)?;
  copy_digest(&mut file, &mut io::sink()).map(|(_, digest)| digest)
}

static STAGE_ID: AtomicU64 = AtomicU64::new(0);

/// A scratch directory under the cache root, removed when it is dropped.
pub(crate) struct Stage {
  base: PathBuf,
  dir: PathBuf,
}

impl Stage {
  pub(crate) fn new(root: &Path, step: Step) -> Result<Self> {
    let base = root.join(TMP);
    fs::create_dir_all(&base).map_err(|err| Error::io(step, err))?;
    loop {
      let at = STAGE_ID.fetch_add(1, Ordering::Relaxed);
      let dir = base.join(format!("{}-{at}", process::id()));
      match fs::create_dir(&dir) {
        Ok(()) => {
          return Ok(Self { base, dir });
        }
        Err(err) if err.kind() == io::ErrorKind::AlreadyExists => continue,
        Err(err) => return Err(Error::io(step, err)),
      }
    }
  }

  pub(crate) fn path(&self) -> &Path {
    &self.dir
  }
}

impl Drop for Stage {
  fn drop(&mut self) {
    let _ = fs::remove_dir_all(&self.dir);
    let _ = fs::remove_dir(&self.base);
  }
}

/// Moves a complete tree into the cache. A parallel install that won the
/// rename is left in place.
pub(crate) fn place(src: &Path, dest: &Path) -> io::Result<bool> {
  if let Some(parent) = dest.parent() {
    fs::create_dir_all(parent)?;
  }
  if dest.is_dir() {
    return Ok(false);
  }
  match fs::rename(src, dest) {
    Ok(()) => Ok(true),
    Err(_) if dest.is_dir() => Ok(false),
    Err(err) => Err(err),
  }
}
