//! An SVG to the pixels of one icon: the crop box, the margin around it, the
//! colour under it and the corners.

use std::{
  fs,
  sync::{Arc, OnceLock},
  time::UNIX_EPOCH,
};

use fearless_simd::{Level, Simd, dispatch, prelude::*, u8x16, u16x8};
use fontdb::{Database, Source};
use image::{Rgba, RgbaImage};
use resvg::{
  render,
  tiny_skia::{Color, Pixmap, Transform},
  usvg::{Options, Tree, fontdb},
};
use sha2::{Digest, Sha256};

use crate::{
  cache::hex,
  error::{Error, Result},
};

/// The largest pad that leaves the drawing a side: at 0.5 the margins meet in
/// the middle. The same bound as `PAD_MAX` in `crate/tool/cfg/src/manifest.rs`,
/// whose check has to stay in step with this one.
pub const PAD_MAX: f32 = 0.5;

/// How an icon is drawn out of the logo: `crop` is the box of the logo, each
/// value a share of the canvas; `pad` the margin around the drawing, a share
/// of the icon side; `bg` the colour under it, `None` for transparent;
/// `radius` the roundness of the corners, a share of the half side.
#[derive(Clone, Copy, Debug)]
pub struct Look {
  pub(crate) crop: [f32; 4],
  pub(crate) pad: f32,
  pub(crate) bg: Option<Rgba<u8>>,
  pub(crate) radius: f32,
}

/// The bytes of a look in the key of a cache: six shares and a colour.
const LOOK_LEN: usize = 6 * 4 + 4;

impl Default for Look {
  fn default() -> Self {
    Self {
      crop: [0.0, 0.0, 1.0, 1.0],
      pad: 0.0,
      bg: None,
      radius: 0.0,
    }
  }
}

impl Look {
  /// The look of `web0.nt`: a crop box, a margin, a colour and a corner. The
  /// colour is `RRGGBB`, an empty text for transparent. The margin has to
  /// leave the drawing a side; the corner is cut back to the square below it
  /// and to the circle above it.
  pub fn new(crop: [f32; 4], pad: f32, bg: &str, radius: f32) -> Result<Self> {
    let [x, y, w, h] = crop;
    // A box computed out of the drawing can end a rounding step past the
    // edge.
    if [x, y, w, h].iter().any(|v| !(0.0..=1.0).contains(v))
      || w <= 0.0
      || h <= 0.0
      || x + w > 1.0 + f32::EPSILON
      || y + h > 1.0 + f32::EPSILON
    {
      return Err(Error::Crop(crop));
    }
    let bg = match bg {
      "" => None,
      text => Some(parse_hex(text).ok_or_else(|| Error::Bg(text.into()))?),
    };
    if !(0.0..PAD_MAX).contains(&pad) {
      return Err(Error::Pad(pad));
    }
    if !radius.is_finite() {
      return Err(Error::Radius(radius));
    }
    Ok(Self {
      crop,
      pad,
      bg,
      radius: radius.clamp(0.0, 1.0),
    })
  }

  /// The box of the logo the icon shows.
  pub fn crop(self) -> [f32; 4] {
    self.crop
  }

  /// The empty margin around the drawing, a share of the side.
  pub fn pad(self) -> f32 {
    self.pad
  }

  /// The colour under the drawing, `None` for transparent.
  pub fn bg(self) -> Option<Rgba<u8>> {
    self.bg
  }

  /// The roundness of the corners, a share of the half side.
  pub fn radius(self) -> f32 {
    self.radius
  }

  /// Whether the pixels under the drawing are opaque everywhere.
  pub fn is_opaque(self) -> bool {
    self.bg.is_some() && self.radius <= 0.0
  }

  /// The look as the part of a key it decides on: the crop, the margin, the
  /// colour and the corner.
  pub(crate) fn key(self) -> [u8; LOOK_LEN] {
    let mut out = [0; LOOK_LEN];
    for (idx, value) in self
      .crop
      .into_iter()
      .chain([self.pad, self.radius])
      .enumerate()
    {
      out[idx * 4..idx * 4 + 4].copy_from_slice(&value.to_bits().to_le_bytes());
    }
    out[6 * 4..].copy_from_slice(&self.bg.map_or([0; 4], |color| color.0));
    out
  }
}

/// `RRGGBB`, opaque.
pub(crate) fn parse_hex(text: &str) -> Option<Rgba<u8>> {
  let text = text.strip_prefix('#').unwrap_or(text);
  if text.len() != 6 || !text.bytes().all(|b| b.is_ascii_hexdigit()) {
    return None;
  }
  let at = |from: usize| u8::from_str_radix(&text[from..from + 2], 16).ok();
  Some(Rgba([at(0)?, at(2)?, at(4)?, 255]))
}

/// The fonts of the system, and the digest of the files they are in: a logo
/// that draws text comes out differently when they change. Read once for the
/// process.
struct Font {
  db: Arc<fontdb::Database>,
  digest: String,
}

static FONT: OnceLock<Font> = OnceLock::new();

/// The empty database of a logo that draws no text: no font is read, so one
/// instance serves every parse of it.
static EMPTY_DB: OnceLock<Arc<Database>> = OnceLock::new();

fn font() -> &'static Font {
  FONT.get_or_init(|| {
    let mut db = Database::new();
    db.load_system_fonts();
    let mut path_li = Vec::new();
    for face in db.faces() {
      if let Source::File(path) = &face.source {
        path_li.push((path, face.index));
      }
    }
    path_li.sort_unstable();
    let mut hasher = Sha256::new();
    for (path, index) in path_li {
      hasher.update(path.as_os_str().as_encoded_bytes());
      hasher.update(index.to_le_bytes());
      // A font rewritten in place is another font.
      if let Ok(meta) = fs::metadata(path) {
        hasher.update(meta.len().to_le_bytes());
        if let Ok(time) = meta.modified()
          && let Ok(since) = time.duration_since(UNIX_EPOCH)
        {
          hasher.update(since.as_nanos().to_le_bytes());
        }
      }
    }
    Font {
      db: Arc::new(db),
      digest: hex(&hasher.finalize()),
    }
  })
}

/// A logo read once, drawn at any size.
pub struct Logo {
  tree: Tree,
  /// The canvas of the SVG, in user units.
  width: f32,
  height: f32,
  /// The digest of the text it was read from, for the cache.
  digest: String,
  /// The fonts its text is laid out with, `None` when it draws no text.
  font: Option<&'static Font>,
}

impl Logo {
  /// Reads the text of an SVG. A logo that draws text is laid out with the
  /// fonts of the system: without them a `text` element is left out silently.
  /// They cost a walk over the system, so a logo without text never reads
  /// them.
  pub fn parse(text: &str) -> Result<Self> {
    let font = text.contains("<text").then(font);
    let fontdb = font.map_or_else(
      || EMPTY_DB.get_or_init(|| Arc::new(Database::new())).clone(),
      |font| font.db.clone(),
    );
    let tree = Tree::from_str(
      text,
      &Options {
        fontdb,
        ..Options::default()
      },
    )?;
    let size = tree.size();
    Ok(Self {
      tree,
      width: size.width(),
      height: size.height(),
      digest: hex(&Sha256::digest(text.as_bytes())),
      font,
    })
  }

  /// The digest of the text this logo was read from.
  pub fn digest(&self) -> &str {
    &self.digest
  }

  /// The fonts the logo draws with, as the bytes a key is made of.
  pub(crate) fn font_digest(&self) -> &'static [u8] {
    self
      .font
      .map_or(b"".as_slice(), |font| font.digest.as_bytes())
  }

  /// The smallest crop that keeps the whole drawing, stroke included: the box
  /// of what the logo draws, each value a share of the canvas. It is what
  /// `Look::new` takes, so a logo with a wide margin around its art fills its
  /// icon. `None` when the logo draws nothing.
  pub fn auto_trim(&self) -> Option<[f32; 4]> {
    let rect = self.tree.root().abs_stroke_bounding_box();
    // The part of the box that lies on the canvas.
    let (left, top) = (rect.left().max(0.0), rect.top().max(0.0));
    let (right, bottom) = (rect.right().min(self.width), rect.bottom().min(self.height));
    let [w, h] = [right - left, bottom - top];
    if w <= 0.0 || h <= 0.0 {
      return None;
    }
    Some([
      left / self.width,
      top / self.height,
      w / self.width,
      h / self.height,
    ])
  }

  /// The icon at `side` pixels. With `opaque` the icon is left opaque: what
  /// the look leaves transparent is laid over black, the iOS rule.
  pub fn render(&self, look: Look, side: u32, opaque: bool) -> Result<RgbaImage> {
    if side == 0 {
      return Err(Error::Size(side));
    }
    let mut pixmap = Pixmap::new(side, side).ok_or(Error::Pixmap(side))?;
    if let Some(bg) = look.bg {
      pixmap.fill(to_skia(bg));
    }
    // The crop box in user units, and the square it goes into.
    let [x, y, w, h] = look.crop;
    let (left, top) = (x * self.width, y * self.height);
    let (box_w, box_h) = (w * self.width, h * self.height);
    let inner = side as f32 * (1.0 - 2.0 * look.pad);
    let scale = (inner / box_w).min(inner / box_h);
    let drawn_w = box_w * scale;
    let drawn_h = box_h * scale;
    let transform = Transform::from_translate(
      (side as f32 - drawn_w) / 2.0 - left * scale,
      (side as f32 - drawn_h) / 2.0 - top * scale,
    )
    .pre_scale(scale, scale);
    render(&self.tree, transform, &mut pixmap.as_mut());
    let mut img = RgbaImage::from_raw(side, side, pixmap.take()).ok_or(Error::Size(side))?;
    finish(&mut img, look.radius, opaque, Level::new());
    Ok(img)
  }
}

fn to_skia(color: Rgba<u8>) -> Color {
  let [r, g, b, a] = color.0;
  Color::from_rgba8(r, g, b, a)
}

/// Turns a premultiplied pixmap into straight alpha, clears what lies outside
/// the rounded square and, for an opaque icon, lays what is left over black.
/// `radius` is a share of the half side. The whole work is one pass over the
/// pixels and no extra buffer.
fn finish(img: &mut RgbaImage, radius: f32, opaque: bool, level: Level) {
  let side = img.width() as f32;
  let half = side / 2.0;
  let r = radius * half;
  let inner = half - r;
  let round = radius > 0.0;
  dispatch!(level, simd => finish_kernel(simd, img, half, r, inner, round, opaque));
}

/// The alpha of the four pixels of a block, one per channel: byte 3 of each.
const ALPHA_LANE: [u8; 16] = [3, 3, 3, 3, 7, 7, 7, 7, 11, 11, 11, 11, 15, 15, 15, 15];

/// The lanes of the alpha channel in a `u16x8` of two pixels.
const ALPHA_BIT: u64 = 0b1000_1000;

#[inline(always)]
fn finish_kernel<S: Simd>(
  simd: S,
  img: &mut RgbaImage,
  half: f32,
  r: f32,
  inner: f32,
  round: bool,
  opaque: bool,
) {
  let row_len = img.width() as usize * 4;
  for (y, row) in img.as_mut().chunks_exact_mut(row_len).enumerate() {
    if opaque {
      let (block_li, tail) = row.as_chunks_mut::<16>();
      for (at, block) in block_li.iter_mut().enumerate() {
        let x = at * 4;
        for (k, pixel) in block.as_chunks_mut::<4>().0.iter_mut().enumerate() {
          straight(pixel, x + k, y, half, r, inner, round);
        }
        over_black(simd, block);
      }
      let x = block_li.len() * 4;
      for (k, pixel) in tail.as_chunks_mut::<4>().0.iter_mut().enumerate() {
        straight(pixel, x + k, y, half, r, inner, round);
        over_black_pixel(pixel);
      }
    } else {
      for (x, pixel) in row.as_chunks_mut::<4>().0.iter_mut().enumerate() {
        straight(pixel, x, y, half, r, inner, round);
      }
    }
  }
}

/// The part of `finish` that has no constant divisor: premultiplication undone
/// by the alpha of the pixel and the rounded corner.
#[inline(always)]
fn straight(pixel: &mut [u8], x: usize, y: usize, half: f32, r: f32, inner: f32, round: bool) {
  // tiny-skia keeps premultiplied pixels, a PNG wants straight ones.
  let a = pixel[3] as u32;
  if a != 0 && a != 255 {
    for channel in &mut pixel[..3] {
      *channel = ((*channel as u32 * 255 + a / 2) / a) as u8;
    }
  }
  if round {
    let dx = ((x as f32 + 0.5) - half).abs();
    let dy = ((y as f32 + 0.5) - half).abs();
    if dx > inner && dy > inner {
      let (ox, oy) = (dx - inner, dy - inner);
      // One pixel of antialiasing along the arc.
      let cover = (r + 0.5 - (ox * ox + oy * oy).sqrt()).clamp(0.0, 1.0);
      if cover < 1.0 {
        pixel[3] = (a as f32 * cover).round() as u8;
      }
    }
  }
}

/// Lays four pixels over black. A block whose pixels are all opaque is left
/// as it is: their channels are straight already.
#[inline(always)]
fn over_black<S: Simd>(simd: S, block: &mut [u8]) {
  let byte = u8x16::from_slice(simd, block);
  let alpha = byte.swizzle_dyn(u8x16::from_slice(simd, &ALPHA_LANE));
  let full = u8x16::splat(simd, 255);
  if !simd.any_false_mask8x16(simd.simd_eq_u8x16(alpha, full)) {
    return;
  }
  let (low, high) = byte.widen();
  let (low_a, high_a) = alpha.widen();
  let full = u16x8::splat(simd, 255);
  let alpha_lane = simd.from_bitmask_mask16x8(ALPHA_BIT);
  let over = |c: u16x8<S>, a: u16x8<S>| {
    // `channel * a / 255`, rounded down as the scalar `/` does; the `+ 1`
    // and the shift divide by 255 exactly for `t <= 65025`.
    let t = c * a;
    (t + u16x8::splat(simd, 1) + (t >> 8)) >> 8
  };
  let low = alpha_lane.select(full, over(low, low_a));
  let high = alpha_lane.select(full, over(high, high_a));
  low.narrow(high).store_slice(block);
}

#[inline(always)]
fn over_black_pixel(pixel: &mut [u8]) {
  let a = pixel[3] as u32;
  for channel in &mut pixel[..3] {
    *channel = (*channel as u32 * a / 255) as u8;
  }
  pixel[3] = 255;
}

#[cfg(test)]
mod tests {
  use super::*;

  const SVG: &str = r##"<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
    <rect width="100" height="100" fill="#1a73e8"/>
  </svg>"##;

  #[test]
  fn a_hex_colour_reads_and_a_bad_one_does_not() {
    assert_eq!(parse_hex("1a73e8"), Some(Rgba([26, 115, 232, 255])));
    assert_eq!(parse_hex("#1A73E8"), Some(Rgba([26, 115, 232, 255])));
    assert_eq!(parse_hex("1a73e"), None);
    assert_eq!(parse_hex("zzzzzz"), None);
  }

  #[test]
  fn a_crop_a_margin_a_colour_and_a_corner() {
    let look = Look::new([0.25, 0.25, 0.5, 0.5], 0.1, "ffffff", 0.5).expect("a look");
    assert_eq!(look.crop(), [0.25, 0.25, 0.5, 0.5]);
    assert_eq!(look.pad(), 0.1);
    assert!(look.bg().is_some());
    assert_eq!(look.radius(), 0.5);
    assert!(!look.is_opaque());
    // A corner above the circle is the circle, not an error.
    assert_eq!(
      Look::new([0.0, 0.0, 1.0, 1.0], 0.0, "", 7.0)
        .expect("a clamped corner")
        .radius(),
      1.0
    );
    assert!(matches!(
      Look::new([0.5, 0.5, 0.6, 0.1], 0.0, "", 0.0),
      Err(Error::Crop(_))
    ));
    assert!(Look::new([0.0, 0.0, 1.0, 1.0], 0.0, "12345", 0.0).is_err());
    // A margin that leaves the drawing no side is refused, so is one that is
    // not a number; the corner that is not one has its own error.
    assert!(matches!(
      Look::new([0.0, 0.0, 1.0, 1.0], PAD_MAX, "", 0.0),
      Err(Error::Pad(PAD_MAX))
    ));
    assert!(matches!(
      Look::new([0.0, 0.0, 1.0, 1.0], f32::NAN, "", 0.0),
      Err(Error::Pad(_))
    ));
    assert!(matches!(
      Look::new([0.0, 0.0, 1.0, 1.0], 0.0, "", f32::NAN),
      Err(Error::Radius(_))
    ));
  }

  #[test]
  fn the_corner_and_the_opaque_rule_touch_the_pixels_they_name() {
    let logo = Logo::parse(SVG).expect("a logo");
    let square = logo
      .render(Look::default(), 16, false)
      .expect("a square icon");
    assert_eq!(square.get_pixel(0, 0).0[3], 255);
    let rounded = logo
      .render(
        Look {
          radius: 1.0,
          bg: Some(Rgba([255, 255, 255, 255])),
          ..Look::default()
        },
        16,
        false,
      )
      .expect("a round icon");
    // The corner falls outside the circle of radius half the side.
    assert_eq!(rounded.get_pixel(0, 0).0[3], 0);
    assert_eq!(rounded.get_pixel(8, 8).0[3], 255);
    let opaque = logo
      .render(Look::default(), 16, true)
      .expect("an opaque icon");
    assert_eq!(opaque.get_pixel(0, 0).0[3], 255);
  }

  #[test]
  fn the_trim_is_the_box_of_the_drawing_and_fills_the_icon_with_it() {
    // A dot in the top left quarter of a canvas that is otherwise empty.
    let dot = Logo::parse(
      r##"<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
      <rect x="10" y="10" width="30" height="30" fill="#ff0000"/>
    </svg>"##,
    )
    .expect("a dot");
    assert_eq!(dot.auto_trim(), Some([0.1, 0.1, 0.3, 0.3]));
    let art = dot.render(Look::default(), 16, false).expect("the canvas");
    // On the canvas the dot covers less than a third of the icon.
    assert_eq!(art.get_pixel(12, 12).0[3], 0);
    let trimmed = Look::new(dot.auto_trim().expect("a box"), 0.0, "", 0.0).expect("a look");
    let art = dot.render(trimmed, 16, false).expect("the box");
    assert_eq!(art.get_pixel(12, 12).0, [255, 0, 0, 255]);
    // A stroke counts as drawn, an empty canvas has no box.
    let ring = Logo::parse(
      r##"<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
      <circle cx="50" cy="50" r="20" fill="none" stroke="#000" stroke-width="10"/>
    </svg>"##,
    )
    .expect("a ring");
    assert_eq!(ring.auto_trim(), Some([0.25, 0.25, 0.5, 0.5]));
    let blank = Logo::parse(
      r##"<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
    </svg>"##,
    )
    .expect("a blank");
    assert_eq!(blank.auto_trim(), None);
  }

  /// The scalar `finish` the dispatched one has to match byte for byte.
  fn finish_scalar(img: &mut RgbaImage, radius: f32, opaque: bool) {
    let side = img.width() as f32;
    let half = side / 2.0;
    let r = radius * half;
    let inner = half - r;
    let round = radius > 0.0;
    for (x, y, pixel) in img.enumerate_pixels_mut() {
      let a = pixel.0[3] as u32;
      if a != 0 && a != 255 {
        for channel in &mut pixel.0[..3] {
          *channel = ((*channel as u32 * 255 + a / 2) / a) as u8;
        }
      }
      if round {
        let dx = ((x as f32 + 0.5) - half).abs();
        let dy = ((y as f32 + 0.5) - half).abs();
        if dx > inner && dy > inner {
          let (ox, oy) = (dx - inner, dy - inner);
          let cover = (r + 0.5 - (ox * ox + oy * oy).sqrt()).clamp(0.0, 1.0);
          if cover < 1.0 {
            pixel.0[3] = (a as f32 * cover).round() as u8;
          }
        }
      }
      if opaque {
        let a = pixel.0[3] as u32;
        for channel in &mut pixel.0[..3] {
          *channel = (*channel as u32 * a / 255) as u8;
        }
        pixel.0[3] = 255;
      }
    }
  }

  #[test]
  fn the_dispatched_finish_matches_the_scalar_one() {
    for side in [1, 3, 7, 15, 17] {
      let case_li = [
        // Clear, fully opaque and half transparent.
        RgbaImage::from_pixel(side, side, Rgba([0, 0, 0, 0])),
        RgbaImage::from_pixel(side, side, Rgba([10, 20, 30, 255])),
        RgbaImage::from_pixel(side, side, Rgba([100, 50, 25, 128])),
        RgbaImage::from_fn(side, side, |x, y| {
          let n = (x * 37 + y * 53) as u8;
          Rgba([
            n,
            n.wrapping_mul(3),
            n.wrapping_add(97),
            (x * 17 + y * 29) as u8,
          ])
        }),
      ];
      for (radius, opaque) in [(0.0, false), (0.0, true), (0.5, false), (0.5, true)] {
        for base in &case_li {
          let mut scalar = base.clone();
          finish_scalar(&mut scalar, radius, opaque);
          for level in [Level::fallback(), Level::new()] {
            let mut dispatched = base.clone();
            finish(&mut dispatched, radius, opaque, level);
            assert_eq!(
              dispatched.as_raw(),
              scalar.as_raw(),
              "side {side}, radius {radius}, opaque {opaque}"
            );
          }
        }
      }
    }
  }

  #[test]
  fn a_large_icon_finishes_the_same() {
    let side = 1024;
    let base = RgbaImage::from_fn(side, side, |x, y| {
      let n = (x * 37 + y * 53) as u8;
      Rgba([
        n,
        n.wrapping_mul(3),
        n.wrapping_add(97),
        (x * 17 + y * 29) as u8,
      ])
    });
    for (radius, opaque) in [(0.0, true), (0.5, true)] {
      let mut scalar = base.clone();
      finish_scalar(&mut scalar, radius, opaque);
      for level in [Level::fallback(), Level::new()] {
        let mut dispatched = base.clone();
        finish(&mut dispatched, radius, opaque, level);
        assert_eq!(dispatched.as_raw(), scalar.as_raw());
      }
    }
  }
}
