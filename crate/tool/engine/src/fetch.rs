//! Downloads from a mirror: the index of a version, then the package the
//! index names. A package is decompressed and checked while it streams into a
//! scratch directory, and only a verified tree is moved into the cache.

use std::{
  fs,
  io::{self, Read},
  path::Path,
  time::Duration,
};

use sha2::{Digest, Sha256};
use ureq::Agent;
use zstd::stream::Decoder;

use crate::{
  Error, Request, Result, Step,
  cache::{self, Engine, Stage},
  mirror::{self, Index},
  pack,
};

const CONNECT_TIMEOUT: Duration = Duration::from_secs(30);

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

/// Fetches the package of a request into the cache: the body is digested,
/// decompressed and unpacked in one pass, then checked against the digest the
/// index names and the manifest the archive carries.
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
  let stage = Stage::new(root, Step::Fetch)?;
  let tree = stage.path().join("tree");
  fs::create_dir(&tree).map_err(|err| Error::io(Step::Fetch, err))?;
  let mut res = agent.get(&url).call()?;
  let raw = HashReader::new(res.body_mut().as_reader());
  let mut decoder = Decoder::new(raw).map_err(|err| Error::io(Step::Fetch, err))?;
  let meta = pack::expand(&mut decoder, Some(&tree), &tree, Step::Fetch)?;
  let mut raw = decoder.finish().into_inner();
  io::copy(&mut raw, &mut io::sink()).map_err(|err| Error::io(Step::Fetch, err))?;
  let got = raw.digest();
  if got != package.sha256 {
    return Err(Error::Hash {
      step: Step::Fetch,
      name: url.into(),
      want: package.sha256.clone().into(),
      got: got.into_boxed_str(),
    });
  }
  let engine = Engine { dir: tree, meta };
  engine.verify_at(req, Step::Fetch)?;
  let dest = cache::dir(root, req);
  if cache::place(&engine.dir, &dest).map_err(|err| Error::io(Step::Fetch, err))? {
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

/// A reader that digests every byte it yields.
struct HashReader<R> {
  inner: R,
  hash: Sha256,
}

impl<R> HashReader<R> {
  fn new(inner: R) -> Self {
    Self {
      inner,
      hash: Sha256::new(),
    }
  }

  fn digest(self) -> String {
    cache::hex(&self.hash.finalize())
  }
}

impl<R: Read> Read for HashReader<R> {
  fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
    let read = self.inner.read(buf)?;
    self.hash.update(&buf[..read]);
    Ok(read)
  }
}
