//! Downloads from a mirror: the index of a version, then the package the
//! index names. A package goes to a scratch directory first, its SHA-256 is
//! checked there, and only a verified tree is moved into the cache.

use std::{
  fs::{self, File},
  io::{BufWriter, Write},
  path::Path,
  time::Duration,
};

use ureq::Agent;

use crate::{
  Error, Request, Result, Step,
  cache::{self, Engine},
  mirror::{self, Index},
  pack,
};

const CONNECT_TIMEOUT: Duration = Duration::from_secs(30);
const WRITE_BUF: usize = 1 << 18;

fn agent() -> Agent {
  Agent::config_builder()
    .timeout_connect(Some(CONNECT_TIMEOUT))
    .build()
    .into()
}

fn read(agent: &Agent, url: &str) -> Result<String> {
  let mut res = agent.get(url).call()?;
  Ok(res.body_mut().read_to_string()?)
}

/// The index of a version.
pub fn index(base: &str, ver: &str) -> Result<Index> {
  let text = read(&agent(), &mirror::url(base, ver, mirror::INDEX))?;
  Index::parse(&text)
}

/// Fetches the package of a request into the cache.
pub fn pull(root: &Path, req: &Request) -> Result<Engine> {
  let base = req.mirror.trim_end_matches('/');
  if base.is_empty() {
    return Err(Error::NoMirror);
  }
  if let Some(engine) = cache::find(root, req)? {
    return Ok(engine);
  }
  let agent = agent();
  let index: Index = {
    let text = read(&agent, &mirror::url(base, req.ver, mirror::INDEX))?;
    Index::parse(&text)?
  };
  let package = index.package(req).ok_or_else(|| Error::NoPackage {
    mirror: base.into(),
    target: req.target,
    mode: req.mode,
    build_key: req.build_key.into(),
  })?;
  if !cache::plain(&package.file) {
    return Err(Error::Name {
      step: Step::Fetch,
      name: package.file.clone().into_boxed_str(),
    });
  }
  if !cache::hex_ok(&package.sha256) {
    return Err(Error::Name {
      step: Step::Fetch,
      name: package.sha256.clone().into_boxed_str(),
    });
  }
  let url = mirror::url(base, req.ver, &package.file);
  let stage = cache::Stage::new(root, Step::Fetch)?;
  let archive = stage.path().join(&package.file);
  download(&agent, &url, &archive, &package.sha256)?;
  let tree = stage.path().join("tree");
  fs::create_dir(&tree).map_err(|err| Error::io(Step::Fetch, err))?;
  pack::expand(&archive, &tree).map_err(|err| Error::io(Step::Fetch, err))?;
  let engine = Engine::open_at(&tree, Step::Fetch)?;
  engine.verify_at(req, Step::Fetch)?;
  engine.check_at(Step::Fetch)?;
  let dest = cache::dir(root, req);
  if cache::place(&tree, &dest).map_err(|err| Error::io(Step::Fetch, err))? {
    return Ok(Engine {
      dir: dest,
      meta: engine.meta,
    });
  }
  // A parallel pull installed the same build first; keep its tree.
  cache::find(root, req)?.ok_or(Error::NoDir {
    step: Step::Fetch,
    dir: dest,
  })
}

fn download(agent: &Agent, url: &str, path: &Path, want: &str) -> Result<()> {
  let mut res = agent.get(url).call()?;
  let file = File::create(path).map_err(|err| Error::io(Step::Fetch, err))?;
  let mut out = BufWriter::with_capacity(WRITE_BUF, file);
  let (_, got) = cache::copy_digest(&mut res.body_mut().as_reader(), &mut out)
    .map_err(|err| Error::io(Step::Fetch, err))?;
  out.flush().map_err(|err| Error::io(Step::Fetch, err))?;
  if got != want {
    return Err(Error::Hash {
      step: Step::Fetch,
      name: url.into(),
      want: want.into(),
      got: got.into_boxed_str(),
    });
  }
  Ok(())
}
