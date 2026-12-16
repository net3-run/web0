use std::{io, path::PathBuf, result::Result as StdResult};

use thiserror::Error;
use web0_cfg::target::Target;

use crate::Mode;

pub type Result<T> = StdResult<T, Error>;

/// What a failure stops, the value being the exit code of the command that
/// reports it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Step {
  Cache = 3,
  Fetch = 4,
  Rebuild = 5,
  Pack = 6,
}

/// The exit codes of a command that supplies an engine.
pub const EXIT_OK: u8 = 0;
pub const EXIT_ARG: u8 = 2;
pub const EXIT_CACHE: u8 = Step::Cache as u8;
pub const EXIT_FETCH: u8 = Step::Fetch as u8;
pub const EXIT_REBUILD: u8 = Step::Rebuild as u8;
pub const EXIT_PACK: u8 = Step::Pack as u8;

#[derive(Debug, Error)]
pub enum Error {
  #[error("{source}")]
  Io {
    step: Step,
    #[source]
    source: io::Error,
  },
  #[error("{name}: {source}")]
  Nt {
    step: Step,
    name: Box<str>,
    #[source]
    source: serde_nt::Error,
  },
  #[error(transparent)]
  Http(#[from] ureq::Error),
  #[error("cannot find the home directory; set WEB0_CACHE_DIR")]
  Home,
  #[error(
    "no cached engine for {ver}/{target}/{mode}; pass --engine-dir <dir>, \
     --mirror <url>, or --rebuild (needs Bun and the source tree)"
  )]
  NoSource {
    ver: Box<str>,
    target: Target,
    mode: Mode,
  },
  #[error("{dir} is not a directory")]
  NoDir { step: Step, dir: PathBuf },
  #[error("{dir} lacks {lack}")]
  Missing {
    step: Step,
    dir: PathBuf,
    lack: Box<str>,
  },
  #[error("{dir} is {got}, not {want}")]
  Wrong {
    step: Step,
    dir: PathBuf,
    got: Box<str>,
    want: Box<str>,
  },
  #[error("{name} has SHA-256 {got}, not {want}")]
  Hash {
    step: Step,
    name: Box<str>,
    want: Box<str>,
    got: Box<str>,
  },
  #[error("bad file or digest name {name:?}")]
  Name { step: Step, name: Box<str> },
  #[error("{name} is not listed in engine_meta.nt")]
  Extra { step: Step, name: Box<str> },
  #[error("mirror {mirror} has no package for {target}/{mode}/{build_key}")]
  NoPackage {
    mirror: Box<str>,
    target: Target,
    mode: Mode,
    build_key: Box<str>,
  },
  #[error("no mirror URL: pass --mirror <url>")]
  NoMirror,
  #[error("no script/build.js in {0}; set WEB0_SRC_DIR")]
  NoSrc(PathBuf),
  #[error("bun not found; rebuild needs Bun and the source tree")]
  Bun,
  #[error("bun script/build.js exited with {code}: {text}")]
  Build { code: i32, text: Box<str> },
  #[error("unexpected output of script/build.js: {0}")]
  Output(Box<str>),
}

impl Error {
  pub(crate) fn io(step: Step, source: io::Error) -> Self {
    Self::Io { step, source }
  }

  /// The exit code of the command that reports this failure.
  pub const fn code(&self) -> u8 {
    match self {
      Self::NoSource { .. } | Self::NoMirror | Self::Home => EXIT_ARG,
      Self::Http(_) | Self::NoPackage { .. } => EXIT_FETCH,
      Self::Nt { step, .. }
      | Self::NoDir { step, .. }
      | Self::Missing { step, .. }
      | Self::Wrong { step, .. }
      | Self::Hash { step, .. }
      | Self::Name { step, .. }
      | Self::Extra { step, .. }
      | Self::Io { step, .. } => *step as u8,
      Self::NoSrc(_) | Self::Bun | Self::Build { .. } | Self::Output(_) => EXIT_REBUILD,
    }
  }
}
