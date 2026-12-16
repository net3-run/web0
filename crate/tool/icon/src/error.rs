use std::{io, result::Result as StdResult};

use resvg::usvg;
use thiserror::Error;

pub type Result<T> = StdResult<T, Error>;

#[derive(Debug, Error)]
pub enum Error {
  #[error(transparent)]
  Svg(#[from] usvg::Error),
  #[error(transparent)]
  Io(#[from] io::Error),
  #[error(transparent)]
  Png(#[from] image::ImageError),
  #[error(transparent)]
  Json(#[from] sonic_rs::Error),
  #[error("icon size {0} is not a square of a positive side")]
  Size(u32),
  #[error("crop {0:?} is not a box of the unit square")]
  Crop([f32; 4]),
  #[error("icon pad {0} is not a share of the side below 0.5")]
  Pad(f32),
  #[error("icon radius {0} is not a finite share")]
  Radius(f32),
  #[error("background {0:?} is not RRGGBB")]
  Bg(Box<str>),
  #[error("a rasterizer turned down {0}x{1}")]
  Pixmap(u32, u32),
  #[error("frame {0}x{1} has no pixels")]
  Frame(u32, u32),
}
