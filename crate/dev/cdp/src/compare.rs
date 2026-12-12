//! The comparison of a screenshot with its golden: the share of the pixels
//! that differ, and a picture with them marked.

#[cfg(test)]
use std::{cell::Cell, thread_local};

use image::{ExtendedColorType, ImageEncoder, Rgba, RgbaImage, codecs::png::PngEncoder};

use crate::Result;

/// The red a pixel that differs is marked in: RGBA.
const RED: [u8; 4] = [255, 0, 0, 255];

#[cfg(test)]
thread_local! {
  /// The PNG decodes of the test running on this thread.
  static DECODE: Cell<usize> = const { Cell::new(0) };
}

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
  // The same file is the same picture, whatever it holds: no decoding.
  if golden == shot {
    return Ok(Diff {
      ratio: 0.0,
      png: None,
    });
  }
  let golden = decode(golden)?;
  let shot = decode(shot)?;
  let (width, height) = golden.dimensions();
  if (width, height) != shot.dimensions() {
    return Ok(Diff {
      ratio: 1.0,
      png: Some(png(&RgbaImage::from_pixel(
        shot.width(),
        shot.height(),
        Rgba(RED),
      ))?),
    });
  }
  // Another encoding of the same pixels is the same picture: no pixel walk.
  if golden.as_raw() == shot.as_raw() {
    return Ok(Diff {
      ratio: 0.0,
      png: None,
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
  let marked = marked.expect("a differing pixel marks the shot");
  let marked = RgbaImage::from_raw(width, height, marked)
    .expect("the pixels of the shot fill the size of the shot");
  Ok(Diff {
    ratio: different as f64 / total as f64,
    png: Some(png(&marked)?),
  })
}

/// The pixels of a PNG. The decodes of a test are counted on its thread.
fn decode(bytes: &[u8]) -> Result<RgbaImage> {
  #[cfg(test)]
  DECODE.with(|count| count.set(count.get() + 1));
  Ok(image::load_from_memory(bytes)?.into_rgba8())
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

#[cfg(test)]
mod tests {
  use image::{
    ExtendedColorType, ImageEncoder,
    codecs::png::{CompressionType, FilterType, PngEncoder},
  };

  use super::*;

  /// The decodes counted for the test on this thread.
  fn decode_count() -> usize {
    DECODE.with(|count| count.get())
  }

  fn reset_decode_count() {
    DECODE.with(|count| count.set(0));
  }

  /// A PNG of the pixels, in another encoding than `png`.
  fn encode(img: &RgbaImage, compression: CompressionType, filter: FilterType) -> Vec<u8> {
    let mut out = Vec::new();
    PngEncoder::new_with_quality(&mut out, compression, filter)
      .write_image(
        img.as_raw(),
        img.width(),
        img.height(),
        ExtendedColorType::Rgba8,
      )
      .expect("a PNG");
    out
  }

  #[test]
  fn the_same_bytes_are_no_diff_and_no_decode() {
    let img = RgbaImage::from_pixel(3, 2, Rgba([1, 2, 3, 255]));
    let data = png(&img).expect("a PNG");
    reset_decode_count();
    let diff = compare(&data, &data).expect("a comparison");
    assert_eq!(diff.ratio, 0.0);
    assert!(diff.png.is_none());
    assert_eq!(decode_count(), 0);
  }

  #[test]
  fn the_same_pixels_in_another_encoding_are_no_diff() {
    let img = RgbaImage::from_fn(4, 3, |x, y| {
      Rgba([(x * 40) as u8, (y * 60) as u8, ((x + y) * 20) as u8, 255])
    });
    let golden = png(&img).expect("a PNG");
    let shot = encode(&img, CompressionType::Best, FilterType::Sub);
    assert_ne!(golden, shot);
    reset_decode_count();
    let diff = compare(&golden, &shot).expect("a comparison");
    assert_eq!(diff.ratio, 0.0);
    assert!(diff.png.is_none());
    assert_eq!(decode_count(), 2);
  }

  #[test]
  fn a_differing_pixel_is_marked_and_counted() {
    let golden = RgbaImage::from_pixel(3, 3, Rgba([0, 0, 255, 255]));
    let mut shot = golden.clone();
    shot.put_pixel(1, 1, Rgba([0, 255, 0, 255]));
    let diff =
      compare(&png(&golden).expect("a PNG"), &png(&shot).expect("a PNG")).expect("a comparison");
    assert_eq!(diff.ratio, 1.0 / 9.0);
    let marked = image::load_from_memory(&diff.png.expect("a marked picture"))
      .expect("a PNG")
      .to_rgba8();
    assert_eq!(marked.get_pixel(1, 1).0, RED);
    assert_eq!(marked.get_pixel(0, 0).0, [0, 0, 255, 255]);
  }

  #[test]
  fn a_size_that_differs_marks_every_pixel() {
    let golden = RgbaImage::from_pixel(2, 2, Rgba([0, 0, 255, 255]));
    let shot = RgbaImage::from_pixel(3, 1, Rgba([0, 255, 0, 255]));
    let diff =
      compare(&png(&golden).expect("a PNG"), &png(&shot).expect("a PNG")).expect("a comparison");
    assert_eq!(diff.ratio, 1.0);
    let marked = image::load_from_memory(&diff.png.expect("a marked picture"))
      .expect("a PNG")
      .to_rgba8();
    assert_eq!(marked.dimensions(), (3, 1));
    assert!(marked.pixels().all(|pixel| pixel.0 == RED));
  }
}
