//! The comparison of a screenshot with its golden: the share of the pixels
//! that differ, and a picture with them marked.

#[cfg(test)]
use std::{cell::Cell, thread_local};

use fearless_simd::{Level, dispatch, prelude::*, u8x16};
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
  compare_at(golden, shot, Level::new())
}

fn compare_at(golden: &[u8], shot: &[u8], level: Level) -> Result<Diff> {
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
  dispatch!(level, simd => scan(simd, golden, shot, &mut different, &mut marked));
  let marked = marked.expect("a differing pixel marks the shot");
  let marked = RgbaImage::from_raw(width, height, marked)
    .expect("the pixels of the shot fill the size of the shot");
  Ok(Diff {
    ratio: different as f64 / total as f64,
    png: Some(png(&marked)?),
  })
}

/// Marks the pixels that differ, four at a time: a block of sixteen bytes that
/// is the same costs one vector compare and no write. Only a differing block
/// falls back to its four pixels, and only a pixel that differs is written.
#[inline(always)]
fn scan<S: Simd>(
  simd: S,
  golden: &[u8],
  shot: &[u8],
  different: &mut u64,
  marked: &mut Option<Vec<u8>>,
) {
  let mut at = 0;
  let (golden_block, golden_tail) = golden.as_chunks::<16>();
  let (shot_block, shot_tail) = shot.as_chunks::<16>();
  for (want, got) in golden_block.iter().zip(shot_block) {
    let same = simd.simd_eq_u8x16(u8x16::from_slice(simd, want), u8x16::from_slice(simd, got));
    if !simd.any_false_mask8x16(same) {
      at += 4;
      continue;
    }
    let out = marked.get_or_insert_with(|| shot.to_vec());
    let (want, _) = want.as_chunks::<4>();
    let (got, _) = got.as_chunks::<4>();
    for (k, (want, got)) in want.iter().zip(got).enumerate() {
      if want != got {
        *different += 1;
        let px = (at + k) * 4;
        out[px..px + 4].copy_from_slice(&RED);
      }
    }
    at += 4;
  }
  let (golden_tail, _) = golden_tail.as_chunks::<4>();
  let (shot_tail, _) = shot_tail.as_chunks::<4>();
  for (k, (want, got)) in golden_tail.iter().zip(shot_tail).enumerate() {
    if want != got {
      *different += 1;
      let px = (at + k) * 4;
      marked.get_or_insert_with(|| shot.to_vec())[px..px + 4].copy_from_slice(&RED);
    }
  }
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

  /// A picture whose pixels all tell each other apart.
  fn picture(width: u32, height: u32) -> RgbaImage {
    RgbaImage::from_fn(width, height, |x, y| {
      Rgba([(x * 37 + y * 11) as u8, (y * 53) as u8, (x * 29) as u8, 255])
    })
  }

  #[test]
  fn the_levels_agree_on_the_marked_shot() {
    for (width, height) in [(1, 1), (1, 3), (3, 1), (5, 5), (17, 4)] {
      let golden = picture(width, height);
      let total = (width * height) as usize;
      let case_li = [
        vec![0],
        vec![total / 2],
        vec![total - 1],
        (0..total).collect::<Vec<_>>(),
      ];
      for at_li in case_li {
        let mut shot = golden.clone();
        for &at in &at_li {
          let x = at as u32 % width;
          let y = at as u32 / width;
          let [r, g, b, a] = shot.get_pixel(x, y).0;
          shot.put_pixel(x, y, Rgba([r ^ 0xff, g, b, a]));
        }
        let (golden, shot) = (png(&golden).expect("a PNG"), png(&shot).expect("a PNG"));
        let fallback = compare_at(&golden, &shot, Level::fallback()).expect("a comparison");
        let simd = compare_at(&golden, &shot, Level::new()).expect("a comparison");
        assert_eq!(fallback.ratio, simd.ratio);
        assert_eq!(fallback.png, simd.png);
        assert_eq!(fallback.ratio, at_li.len() as f64 / total as f64);
        let marked = image::load_from_memory(&simd.png.expect("a marked picture"))
          .expect("a PNG")
          .to_rgba8();
        let shot = image::load_from_memory(&shot).expect("a PNG").to_rgba8();
        for (x, y, pixel) in marked.enumerate_pixels() {
          let at = (y * width + x) as usize;
          let want = if at_li.contains(&at) {
            RED
          } else {
            shot.get_pixel(x, y).0
          };
          assert_eq!(pixel.0, want);
        }
      }
    }
  }
}
