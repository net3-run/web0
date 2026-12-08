use std::result::Result as StdResult;

use thiserror::Error;

use crate::target::Target;

pub type Result<T> = StdResult<T, Error>;

#[derive(Debug, Error)]
pub enum Error {
  #[error(transparent)]
  Nt(#[from] serde_nt::Error),
  #[error(transparent)]
  Json(#[from] sonic_rs::Error),
  #[error("unknown target {0:?}")]
  Target(Box<str>),
  #[error("unknown feature {0:?}")]
  Feature(Box<str>),
  #[error("{target} refuses {feature:?}")]
  Ban { target: Target, feature: Box<str> },
  #[error("icon_crop {0:?} is not a box of the unit square")]
  Crop([f32; 4]),
  #[error("icon_pad {0} is not a share of the side below 0.5")]
  Pad(f32),
  #[error("icon_radius {0} is not a share of the half side below 1")]
  Radius(f32),
}
