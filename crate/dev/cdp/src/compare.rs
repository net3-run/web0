//! The comparison of a screenshot with its golden: the share of the pixels
//! that differ, and a picture with them marked.

use image::{ExtendedColorType, ImageEncoder, Rgba, RgbaImage, codecs::png::PngEncoder};

use crate::Result;

/// The red a pixel that differs is marked in: RGBA.
const RED: [u8; 4] = [255, 0, 0, 255];

/// What a comparison came to.
#[derive(Debug)]
pub struct Diff {
  /// The share of the pixels that differ, 0 to 1.
  pub ratio: f64,
  /// The screenshot with every pixel that differs marked red, a PNG. None
  /// where the two are the same picture.
  pub png: Option<Vec<u8>>,
}

impl Diff {
  /// The share in percent, as the script names the threshold.
  pub fn percent(&self) -> f64 {
    self.ratio * 100.0
  }
}

/// Compares a screenshot with its golden, both PNG. A size that differs is
/// every pixel of the screenshot marked red: there is nothing to line up.
pub fn compare(golden: &[u8], shot: &[u8]) -> Result<Diff> {
  let golden = image::load_from_memory(golden)?.to_rgba8();
  let shot = image::load_from_memory(shot)?.to_rgba8();
  let (width, height) = golden.dimensions();
  if (width, height) != shot.dimensions() {
    let mut marked = shot.clone();
    for pixel in marked.pixels_mut() {
      *pixel = Rgba(RED);
    }
    return Ok(Diff {
      ratio: 1.0,
      png: Some(png(&marked)?),
    });
  }
  let (golden, shot) = (golden.as_raw(), shot.as_raw());
  let total = (width as usize) * (height as usize);
  let mut different = 0u64;
  let mut marked: Option<Vec<u8>> = None;
  for at in 0..total {
    let want = &golden[at * 4..at * 4 + 4];
    let got = &shot[at * 4..at * 4 + 4];
    if want != got {
      different += 1;
      marked.get_or_insert_with(|| shot.to_vec())[at * 4..at * 4 + 4].copy_from_slice(&RED);
    }
  }
  let Some(marked) = marked else {
    return Ok(Diff {
      ratio: 0.0,
      png: None,
    });
  };
  let marked = RgbaImage::from_raw(width, height, marked)
    .expect("the pixels of the shot fill the size of the shot");
  Ok(Diff {
    ratio: different as f64 / total as f64,
    png: Some(png(&marked)?),
  })
}

/// The PNG of an image, with its alpha channel.
pub fn png(img: &RgbaImage) -> Result<Vec<u8>> {
  let mut out = Vec::new();
  PngEncoder::new(&mut out).write_image(
    img.as_raw(),
    img.width(),
    img.height(),
    ExtendedColorType::Rgba8,
  )?;
  Ok(out)
}
