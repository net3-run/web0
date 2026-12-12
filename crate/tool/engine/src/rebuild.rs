//! Rebuilds the engine from the source tree, a maintainer path: Bun and the
//! Chromium tree have to be there, and a missing Bun is an error rather than
//! a silent fallback to a prebuilt engine.

use std::{
  env, fs, io,
  path::{Path, PathBuf},
  process::{Command, Stdio},
  thread,
};

use web0_cfg::target::Target;

use crate::{
  Error, FileMeta, Meta, Mode, Request, Result, Step,
  cache::{self, Engine, Stage},
};

/// The repository root of a source tree; when it is unset the search walks
/// up from the current directory.
pub const SRC_ENV: &str = "WEB0_SRC_DIR";
/// The Bun of the PATH.
pub const BUN: &str = "bun";

const BUILD: &str = "script/build.js";
const HEADER: &str = "embed/include/web0_engine.h";
const TAIL_LINE: usize = 12;

/// The repository root that holds `script/build.js`.
pub fn source() -> Result<PathBuf> {
  if let Some(dir) = env::var_os(SRC_ENV).filter(|dir| !dir.is_empty()) {
    let dir = PathBuf::from(dir);
    return if dir.join(BUILD).is_file() {
      Ok(dir)
    } else {
      Err(Error::NoSrc(dir))
    };
  }
  let start = env::current_dir().map_err(|err| Error::io(Step::Rebuild, err))?;
  let mut dir = start.as_path();
  loop {
    if dir.join(BUILD).is_file() {
      return Ok(dir.into());
    }
    match dir.parent() {
      Some(parent) => dir = parent,
      None => return Err(Error::NoSrc(start)),
    }
  }
}

/// Runs `bun script/build.js --features <names> <ninja target>` in the source
/// tree and registers the artifacts in the cache.
pub fn build(
  root: &Path,
  req: &Request,
  src_dir: Option<&Path>,
  bun: Option<&Path>,
) -> Result<Engine> {
  let src = match src_dir {
    Some(dir) => {
      if !dir.join(BUILD).is_file() {
        return Err(Error::NoSrc(dir.into()));
      }
      dir.to_path_buf()
    }
    None => source()?,
  };
  let out = Command::new(bun.unwrap_or_else(|| Path::new(BUN)))
    .current_dir(&src)
    .arg(BUILD)
    .arg("--features")
    .arg(req.feature_li.join(","))
    .arg(req.mode.ninja_target())
    .stdout(Stdio::piped())
    .stderr(Stdio::piped())
    .output()
    .map_err(spawn_err)?;
  let stdout = String::from_utf8_lossy(&out.stdout);
  let stderr = String::from_utf8_lossy(&out.stderr);
  if !out.status.success() {
    let text = if stderr.trim().is_empty() {
      tail(&stdout)
    } else {
      tail(&stderr)
    };
    return Err(Error::Build {
      code: out.status.code().unwrap_or(-1),
      text,
    });
  }
  let key = line_val(&stdout, "build key: ").ok_or_else(|| Error::Output(tail(&stdout)))?;
  if key != req.build_key {
    return Err(Error::Wrong {
      step: Step::Rebuild,
      dir: src,
      got: format!("build key {key}").into_boxed_str(),
      want: format!("build key {}", req.build_key).into_boxed_str(),
    });
  }
  let args = line_val(&stdout, "args: ").ok_or_else(|| Error::Output(tail(&stdout)))?;
  let out_dir = Path::new(args)
    .parent()
    .ok_or_else(|| Error::Output(tail(&stdout)))?;
  let art_li = artifact_li(out_dir, &src, req.target, req.mode)?;
  let stage = Stage::new(root, Step::Rebuild)?;
  // `fs::copy` clones on a filesystem that supports it, so a large artifact
  // is not read through the user space at all.
  for (name, from) in &art_li {
    fs::copy(from, stage.path().join(name)).map_err(|err| Error::io(Step::Rebuild, err))?;
  }
  let file_li = digest_li(stage.path(), &art_li)?;
  let meta = Meta {
    version: req.ver.into(),
    target: req.target,
    mode: req.mode,
    build_key: req.build_key.into(),
    file_li,
  };
  meta.write_at(stage.path(), Step::Rebuild)?;
  let engine = Engine::open_at(stage.path(), Step::Rebuild)?;
  engine.verify_at(req, Step::Rebuild)?;
  let dest = cache::dir(root, req);
  if cache::place(stage.path(), &dest).map_err(|err| Error::io(Step::Rebuild, err))? {
    return Ok(Engine {
      dir: dest,
      meta: engine.meta,
    });
  }
  cache::find(root, req)?.ok_or(Error::NoDir {
    step: Step::Rebuild,
    dir: dest,
  })
}

/// What a rebuild has to copy: the library or archive, the header, the
/// runtime data, the optional V8 snapshot and, for a static build, the flags
/// its shell links with.
fn artifact_li(
  out_dir: &Path,
  src: &Path,
  target: Target,
  mode: Mode,
) -> Result<Vec<(String, PathBuf)>> {
  let lib = mode.lib_name(target);
  let mut art_li: Vec<(String, PathBuf)> = vec![
    (lib.into(), out_dir.join(lib)),
    (cache::HEADER.into(), src.join(HEADER)),
    (cache::PAK.into(), out_dir.join(cache::PAK)),
    (cache::ICU.into(), out_dir.join(cache::ICU)),
  ];
  if mode == Mode::Static {
    art_li.push((cache::LINK_FLAG.into(), out_dir.join(cache::LINK_FLAG)));
  }
  if out_dir.is_dir() {
    for entry in fs::read_dir(out_dir).map_err(|err| Error::io(Step::Rebuild, err))? {
      let entry = entry.map_err(|err| Error::io(Step::Rebuild, err))?;
      if !entry
        .file_type()
        .map_err(|err| Error::io(Step::Rebuild, err))?
        .is_file()
      {
        continue;
      }
      let name = entry.file_name();
      let Some(name) = name.to_str() else {
        continue;
      };
      if is_snapshot(name) {
        art_li.push((name.into(), entry.path()));
      }
    }
  }
  art_li.sort_unstable_by(|a, b| a.0.cmp(&b.0));
  let lack: Vec<&str> = art_li
    .iter()
    .filter(|(_, path)| !path.is_file())
    .map(|(name, _)| name.as_str())
    .collect();
  if !lack.is_empty() {
    return Err(Error::Missing {
      step: Step::Rebuild,
      dir: out_dir.into(),
      lack: lack.join(", ").into_boxed_str(),
    });
  }
  Ok(art_li)
}

fn is_snapshot(name: &str) -> bool {
  name == cache::SNAPSHOT_BLOB || (name.starts_with(cache::SNAPSHOT) && name.ends_with(".bin"))
}

/// Digests the artifacts copied into `stage`, one thread per chunk of the
/// cores. The list keeps the order of `art_li`.
fn digest_li(stage: &Path, art_li: &[(String, PathBuf)]) -> Result<Vec<FileMeta>> {
  let n = art_li.len();
  let chunk_n = n.div_ceil(cache::core_n().min(n));
  let mut file_li: Vec<FileMeta> = art_li
    .iter()
    .map(|(name, _)| FileMeta {
      name: name.clone(),
      sha256: String::new(),
    })
    .collect();
  thread::scope(|scope| {
    let handle_li: Vec<_> = art_li
      .chunks(chunk_n)
      .zip(file_li.chunks_mut(chunk_n))
      .map(|(art_chunk, file_chunk)| {
        scope.spawn(move || {
          art_chunk
            .iter()
            .zip(file_chunk)
            .try_for_each(|((name, _), file)| {
              file.sha256 = cache::digest_file(&stage.join(name))?;
              Ok(())
            })
        })
      })
      .collect();
    handle_li
      .into_iter()
      .try_for_each(|handle| handle.join().unwrap())
  })
  .map_err(|err| Error::io(Step::Rebuild, err))?;
  Ok(file_li)
}

fn spawn_err(err: io::Error) -> Error {
  if err.kind() == io::ErrorKind::NotFound {
    Error::Bun
  } else {
    Error::io(Step::Rebuild, err)
  }
}

fn line_val<'a>(text: &'a str, prefix: &str) -> Option<&'a str> {
  text
    .lines()
    .find_map(|line| line.strip_prefix(prefix))
    .map(str::trim)
}

/// The last lines of what a failed script said.
fn tail(text: &str) -> Box<str> {
  let text = text.trim();
  if text.is_empty() {
    return "(no output)".into();
  }
  let mut line_li: Vec<&str> = text.lines().rev().take(TAIL_LINE).collect();
  line_li.reverse();
  line_li.join("\n").into_boxed_str()
}
