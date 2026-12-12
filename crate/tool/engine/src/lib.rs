//! Engine supply for the web0 scaffolding: the local cache, mirror downloads,
//! source rebuilds and shareable packages.
//!
//! A request names the engine build an app needs. [`supply`] resolves it from
//! an explicit directory, the cache, a mirror or a rebuild of the source tree.

use std::{env, fmt, path::Path, result::Result as StdResult};

use serde::{Deserialize, Deserializer, Serialize, de};
use web0_cfg::target::{Os, Target};

pub mod cache;
pub mod error;
pub mod fetch;
pub mod mirror;
pub mod pack;
pub mod rebuild;

pub use cache::{Engine, FileMeta, Meta};
pub use error::{
  EXIT_ARG, EXIT_CACHE, EXIT_FETCH, EXIT_OK, EXIT_PACK, EXIT_REBUILD, Error, Result, Step,
};
pub use mirror::{Index, Package};
pub use pack::Packed;

/// The two shapes an engine is supplied in. `rebuild` is a way to get one of
/// them, not a third artifact.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Mode {
  Dylib,
  Static,
}

impl Mode {
  pub const fn name(self) -> &'static str {
    match self {
      Self::Dylib => "dylib",
      Self::Static => "static",
    }
  }

  /// The library or archive of a target: `libweb0_engine.dylib` on macOS,
  /// `web0_engine.dll` on Windows, `libweb0_engine_static.a` elsewhere.
  pub const fn lib_name(self, target: Target) -> &'static str {
    match (self, target.os()) {
      (Self::Dylib, Os::Mac) => "libweb0_engine.dylib",
      (Self::Dylib, Os::Win) => "web0_engine.dll",
      (Self::Dylib, _) => "libweb0_engine.so",
      (Self::Static, Os::Win) => "web0_engine_static.lib",
      (Self::Static, _) => "libweb0_engine_static.a",
    }
  }

  /// The ninja target of a rebuild.
  pub const fn ninja_target(self) -> &'static str {
    match self {
      Self::Dylib => "web0:web0_engine",
      Self::Static => "web0:web0_engine_static",
    }
  }
}

impl fmt::Display for Mode {
  fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
    f.write_str(self.name())
  }
}

/// The engine build an app needs: `build_key` comes from
/// [`web0_cfg::manifest::Manifest::build_key`], `feature_li` is the same set
/// closed over the feature table and spelled by
/// [`web0_cfg::build_key::name_li`]. A rebuild passes those names to
/// `script/build.js`.
#[derive(Clone, Copy, Debug)]
pub struct Request<'a> {
  pub ver: &'a str,
  pub target: Target,
  pub mode: Mode,
  pub build_key: &'a str,
  pub feature_li: &'a [&'a str],
  /// The mirror base URL, `--mirror` or `web0.nt`'s `mirror_url`; empty when
  /// there is none.
  pub mirror: &'a str,
}

/// Where an engine comes from.
#[derive(Clone, Copy, Debug)]
pub enum Origin<'a> {
  /// `WEB0_ENGINE_DIR`, then the cache, then the mirror.
  Auto,
  /// This directory, checked in place.
  Dir(&'a Path),
  /// The source tree, a maintainer path that needs Bun.
  Rebuild,
}

/// Resolves a request into a complete engine directory.
pub fn supply(root: &Path, req: &Request, origin: Origin<'_>) -> Result<Engine> {
  match origin {
    Origin::Dir(dir) => cache::adopt(dir, req),
    Origin::Rebuild => rebuild::build(root, req, None, None),
    Origin::Auto => {
      if let Some(dir) = env::var_os(cache::ENGINE_ENV).filter(|dir| !dir.is_empty()) {
        return cache::adopt(Path::new(&dir), req);
      }
      if let Some(engine) = cache::find(root, req)? {
        return Ok(engine);
      }
      if req.mirror.trim().is_empty() {
        return Err(Error::NoSource {
          ver: req.ver.into(),
          target: req.target,
          mode: req.mode,
        });
      }
      fetch::pull(root, req)
    }
  }
}

pub(crate) fn target_de<'de, D: Deserializer<'de>>(de: D) -> StdResult<Target, D::Error> {
  let text = <&str>::deserialize(de)?;
  Target::by_name(text).ok_or_else(|| de::Error::custom(format!("unknown target {text:?}")))
}
