//! The package index of a mirror. A mirror keeps one index per engine
//! version, `<base>/<version>/engine.nt`, and the archives the index names.

use std::{fs, path::Path};

use serde::{Deserialize, Serialize};
use web0_cfg::target::Target;

use crate::{Error, Mode, Request, Result, Step, target_de};

/// The name of an index under a version directory.
pub const INDEX: &str = "engine.nt";

/// The index of one engine version.
#[derive(Clone, Debug, Deserialize)]
pub struct Index {
  pub package_li: Vec<Package>,
}

/// One engine package the index offers.
#[derive(Clone, Debug, Deserialize)]
pub struct Package {
  pub version: String,
  #[serde(deserialize_with = "target_de")]
  pub target: Target,
  pub mode: Mode,
  pub build_key: String,
  /// The archive name under the version directory, a plain file name.
  pub file: String,
  pub sha256: String,
}

impl Index {
  pub fn parse(text: &str) -> Result<Self> {
    serde_nt::from_str(text).map_err(|source| Error::Nt {
      step: Step::Fetch,
      name: INDEX.into(),
      source,
    })
  }

  pub fn text(&self) -> Result<String> {
    #[derive(Serialize)]
    struct PackageOut<'a> {
      version: &'a str,
      target: &'a str,
      mode: Mode,
      build_key: &'a str,
      file: &'a str,
      sha256: &'a str,
    }
    #[derive(Serialize)]
    struct IndexOut<'a> {
      package_li: Vec<PackageOut<'a>>,
    }
    let out = IndexOut {
      package_li: self
        .package_li
        .iter()
        .map(|package| PackageOut {
          version: &package.version,
          target: package.target.triple(),
          mode: package.mode,
          build_key: &package.build_key,
          file: &package.file,
          sha256: &package.sha256,
        })
        .collect(),
    };
    serde_nt::to_string(&out).map_err(|source| Error::Nt {
      step: Step::Fetch,
      name: INDEX.into(),
      source,
    })
  }

  pub fn write(&self, path: &Path) -> Result<()> {
    let text = self.text()?;
    fs::write(path, text).map_err(|err| Error::io(Step::Fetch, err))
  }

  /// The package of a request: version, target, mode and build key all have
  /// to name it.
  pub fn package(&self, req: &Request) -> Option<&Package> {
    self.package_li.iter().find(|package| {
      package.version == req.ver
        && package.target == req.target
        && package.mode == req.mode
        && package.build_key == req.build_key
    })
  }
}

/// A URL under a mirror base and a version.
pub fn url(base: &str, ver: &str, name: &str) -> String {
  format!("{}/{ver}/{name}", base.trim_end_matches('/'))
}
