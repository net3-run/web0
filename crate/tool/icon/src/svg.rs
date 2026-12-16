//! An SVG to the pixels of one icon: the crop box, the margin around it, the
//! colour under it and the corners.

use std::{
  fs,
  ops::Range,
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
    self.render_frame(look, side, side, false, None, opaque)
  }

  /// The logo drawn straight into the frame of a product image, in one pass
  /// of resvg and one over the pixels. The square of the fit, the smaller
  /// side of the frame for a drawing kept whole and the larger for one that
  /// fills it, sits centred in the frame and holds the crop box centred in
  /// itself, at the scale the square render took, so the box never leaves
  /// the square and `cover` cuts the square with the frame. The colour of
  /// the look fills the square before the pass of resvg lays the drawing
  /// over it; then the rows of the square alone get their alpha
  /// straightened, their corners cut and, when the frame names a colour,
  /// themselves laid over it, and what the logo drew outside its box is
  /// wiped — the pixel an edge of the box crosses mixed by the share of it
  /// the box covers when the drawing spans across, gone whole when it does
  /// not. What the square leaves of the frame keeps the colour of the
  /// frame from the start.
  pub(crate) fn render_frame(
    &self,
    look: Look,
    width: u32,
    height: u32,
    cover: bool,
    bg: Option<Rgba<u8>>,
    opaque: bool,
  ) -> Result<RgbaImage> {
    let mut pixmap = Pixmap::new(width, height).ok_or(Error::Pixmap(width, height))?;
    if let Some(bg) = bg {
      pixmap.fill(to_skia(bg));
    }
    // The square of the fit, and where it sits in the frame, the way `fit`
    // places an image of its side.
    let side = if cover {
      width.max(height)
    } else {
      width.min(height)
    };
    let at = |len: u32| (len as i64 - side as i64) / 2;
    let (ox, oy) = (at(width), at(height));
    if let Some(bg) = look.bg {
      fill_square(&mut pixmap, ox, oy, side, bg);
    }
    // The crop box in user units, and the scale that takes it into the
    // padded square of the fit, one step the square render took: the box
    // stays in the square, which `cover` lets the frame cut.
    let [x, y, w, h] = look.crop;
    let (left, top) = (x * self.width, y * self.height);
    let (box_w, box_h) = (w * self.width, h * self.height);
    let inner = side as f32 * (1.0 - 2.0 * look.pad);
    let scale = (inner / box_w).min(inner / box_h);
    let drawn_w = box_w * scale;
    let drawn_h = box_h * scale;
    // The square sits at a whole offset of the frame; the offset folds into
    // the translate of the transform, which rounds at most an ulp of the
    // sum, a subpixel phase far under a step of coverage.
    let (bx, by) = (
      ox as f32 + (side as f32 - drawn_w) / 2.0,
      oy as f32 + (side as f32 - drawn_h) / 2.0,
    );
    let transform =
      Transform::from_translate(bx - left * scale, by - top * scale).pre_scale(scale, scale);
    render(&self.tree, transform, &mut pixmap.as_mut());
    // resvg lays the whole SVG down, the frame keeps the box alone: what
    // the logo draws outside its box goes back to the colour it was laid
    // on. An edge is crossed in the user units the crop shares live in,
    // where their roundtrip wanders by an ulp or two and the slack follows
    // the canvas instead of the scale of the frame; a crossed edge only
    // trims when the drawing spans across it, holding both sides. The
    // bounds of the drawing bound the wipe, so a logo that keeps to its
    // box wipes nothing.
    let drawing = self.tree.root().abs_stroke_bounding_box();
    let drawing_u = [
      drawing.left(),
      drawing.top(),
      drawing.right(),
      drawing.bottom(),
    ];
    let box_u = [left, top, left + box_w, top + box_h];
    let slack = [self.width * SLACK_SHARE, self.height * SLACK_SHARE];
    let crossed_li = [
      drawing_u[0] < box_u[0] - slack[0],
      drawing_u[1] < box_u[1] - slack[1],
      drawing_u[2] > box_u[2] + slack[0],
      drawing_u[3] > box_u[3] + slack[1],
    ];
    let span_li = [
      drawing_u[2] > box_u[0] + slack[0],
      drawing_u[3] > box_u[1] + slack[1],
      drawing_u[0] < box_u[2] - slack[0],
      drawing_u[1] < box_u[3] - slack[1],
    ];
    let square_px = [
      ox.max(0),
      oy.max(0),
      (ox + side as i64).min(width as i64),
      (oy + side as i64).min(height as i64),
    ];
    let of_x = |u: f32| (u - left) * scale + bx;
    let of_y = |v: f32| (v - top) * scale + by;
    wipe_margin(Wipe {
      canvas: &mut pixmap,
      square: square_px,
      drawing: [
        of_x(drawing_u[0]).floor() as i64,
        of_y(drawing_u[1]).floor() as i64,
        of_x(drawing_u[2]).ceil() as i64,
        of_y(drawing_u[3]).ceil() as i64,
      ],
      box_rect: [bx, by, bx + drawn_w, by + drawn_h],
      crossed_li,
      span_li,
      look: look.bg.unwrap_or(CLEAR),
      frame: bg.unwrap_or(CLEAR),
    });
    let mut img =
      RgbaImage::from_raw(width, height, pixmap.take()).ok_or(Error::Pixmap(width, height))?;
    let half = side as f32 / 2.0;
    let corner = Corner {
      x: ox as f32 + half,
      y: oy as f32 + half,
      half,
      r: look.radius * half,
      inner: half - look.radius * half,
      round: look.radius > 0.0,
    };
    finish(&mut img, corner, opaque, bg, Level::new());
    Ok(img)
  }
}

fn to_skia(color: Rgba<u8>) -> Color {
  let [r, g, b, a] = color.0;
  Color::from_rgba8(r, g, b, a)
}

/// The canvas where nothing was laid: the colour the margins of the frame
/// go back to when neither the look nor the frame names one.
const CLEAR: Rgba<u8> = Rgba([0; 4]);

/// The share of the canvas the bounds of a drawing wander within their
/// roundtrip of the crop through f32: two to the minus 22 of it.
const SLACK_SHARE: f32 = 1.0 / 4_194_304.0;

/// Paints the rows `row_li` of the canvas between the pixel columns `from`
/// and `to` with `color`, replacing what lies there.
fn paint_row_li(
  canvas: &mut Pixmap,
  row_li: Range<usize>,
  from: usize,
  to: usize,
  color: Rgba<u8>,
) {
  let row_len = canvas.width() as usize * 4;
  let all = row_len * row_li.start..row_len * row_li.end;
  for row in canvas.data_mut()[all].chunks_exact_mut(row_len) {
    for pixel in row[from..to].as_chunks_mut::<4>().0 {
      *pixel = color.0;
    }
  }
}

/// Fills the square of `side` pixels at `ox`, `oy` of the canvas with
/// `color`: the colour under the drawing, laid before resvg draws over it.
/// The colour is opaque, so the fill replaces what lies there. The square
/// always meets the canvas, `contain` keeps it inside and `cover` keeps
/// the canvas inside it, so the bands it paints are never empty.
fn fill_square(canvas: &mut Pixmap, ox: i64, oy: i64, side: u32, color: Rgba<u8>) {
  let (width, height) = (canvas.width() as i64, canvas.height() as i64);
  let side = side as i64;
  let (x0, y0) = (ox.max(0), oy.max(0));
  let (x1, y1) = ((ox + side).min(width), (oy + side).min(height));
  paint_row_li(
    canvas,
    y0 as usize..y1 as usize,
    x0 as usize * 4,
    x1 as usize * 4,
    color,
  );
}

/// Paints the pixel rectangle `[x0, x1) × [y0, y1)` of the canvas with
/// `color`, replacing what lies there. A rectangle past the canvas, as the
/// bands of a drawing that stays in its box, paints nothing.
fn wipe(canvas: &mut Pixmap, x0: i64, y0: i64, x1: i64, y1: i64, color: Rgba<u8>) {
  let (x0, y0) = (x0.max(0), y0.max(0));
  let (x1, y1) = (
    x1.min(canvas.width() as i64),
    y1.min(canvas.height() as i64),
  );
  if x0 >= x1 || y0 >= y1 {
    return;
  }
  paint_row_li(
    canvas,
    y0 as usize..y1 as usize,
    x0 as usize * 4,
    x1 as usize * 4,
    color,
  );
}

/// Mixes one pixel toward `base` by the share `f` it keeps of itself: the
/// clip of a pixel the edge of the box crosses, a pixel at a time.
fn mix_pixel(canvas: &mut Pixmap, x: i64, y: i64, f: f32, base: Rgba<u8>) {
  let at = (y as usize * canvas.width() as usize + x as usize) * 4;
  for (channel, base) in canvas.data_mut()[at..at + 4].iter_mut().zip(base.0) {
    *channel = (*channel as f32 * f + base as f32 * (1.0 - f)).round() as u8;
  }
}

/// The wipe of the margins around the box: the canvas, the square of the
/// fit and the bounds of the drawing in the pixels of the canvas, the box
/// in device coordinates, the per-edge verdicts of the crossing and the
/// spanning, and the colours under both regions.
struct Wipe<'a> {
  canvas: &'a mut Pixmap,
  square: [i64; 4],
  drawing: [i64; 4],
  box_rect: [f32; 4],
  crossed_li: [bool; 4],
  span_li: [bool; 4],
  look: Rgba<u8>,
  frame: Rgba<u8>,
}

/// Wipes what the drawing leaves outside the box it is cropped to: within
/// the square back to `look`, the colour under the drawing, outside it back
/// to `frame`, the colour of the frame. resvg lays the whole SVG down, so a
/// logo that draws past its box would leave it in the frame, and the rows
/// the pass over the square never touches would keep it raw. An edge marked
/// crossed wipes the whole pixels of its band, and when the drawing spans
/// across it mixes the pixel it crosses toward the colour by the share of
/// it the box covers; an edge the drawing stays within leaves its pixels
/// alone, and one it crosses without spanning goes into the band whole, so
/// a logo that fills its box keeps the ones on its edges.
fn wipe_margin(margin: Wipe) {
  let Wipe {
    canvas,
    square,
    drawing,
    box_rect,
    crossed_li,
    span_li,
    look,
    frame,
  } = margin;
  // The pixel bounds of the drawing, and the rows and columns it shares
  // with the square.
  let (rx0, ry0) = (drawing[0].max(square[0]), drawing[1].max(square[1]));
  let (rx1, ry1) = (drawing[2].min(square[2]), drawing[3].min(square[3]));
  let (bl, bt, br, bb) = (box_rect[0], box_rect[1], box_rect[2], box_rect[3]);
  // The margin of the square, the colour of the look under the corners:
  // a crossed edge wipes the whole pixels of its band, the pixel it
  // crosses mixing by the share of it the box covers when the drawing
  // spans across, and going into the band whole when it does not.
  if crossed_li[0] {
    let to = if span_li[0] {
      bl.floor() as i64
    } else {
      bl.ceil() as i64
    };
    wipe(canvas, rx0, ry0, to, ry1, look);
    let f = bl.ceil() - bl;
    let at = bl.floor() as i64;
    if span_li[0] && f > 0.0 && (rx0..rx1).contains(&at) {
      for y in ry0..ry1 {
        mix_pixel(canvas, at, y, f, look);
      }
    }
  }
  if crossed_li[1] {
    let to = if span_li[1] {
      bt.floor() as i64
    } else {
      bt.ceil() as i64
    };
    wipe(canvas, rx0, ry0, rx1, to, look);
    let f = bt.ceil() - bt;
    let at = bt.floor() as i64;
    if span_li[1] && f > 0.0 && (ry0..ry1).contains(&at) {
      for x in rx0..rx1 {
        mix_pixel(canvas, x, at, f, look);
      }
    }
  }
  if crossed_li[2] {
    let from = if span_li[2] {
      br.ceil() as i64
    } else {
      br.floor() as i64
    };
    wipe(canvas, from, ry0, rx1, ry1, look);
    let f = br - br.floor();
    let at = br.floor() as i64;
    if span_li[2] && f > 0.0 && (rx0..rx1).contains(&at) {
      for y in ry0..ry1 {
        mix_pixel(canvas, at, y, f, look);
      }
    }
  }
  if crossed_li[3] {
    let from = if span_li[3] {
      bb.ceil() as i64
    } else {
      bb.floor() as i64
    };
    wipe(canvas, rx0, from, rx1, ry1, look);
    let f = bb - bb.floor();
    let at = bb.floor() as i64;
    if span_li[3] && f > 0.0 && (ry0..ry1).contains(&at) {
      for x in rx0..rx1 {
        mix_pixel(canvas, x, at, f, look);
      }
    }
  }
  // The frame around the square, which the pass over the rows of the
  // square never touches: the box holds within the square, so what the
  // drawing leaves here is past the box altogether.
  wipe(
    canvas,
    drawing[0],
    drawing[1],
    drawing[2],
    square[1].min(drawing[3]),
    frame,
  );
  wipe(
    canvas,
    drawing[0],
    square[3].max(drawing[1]),
    drawing[2],
    drawing[3],
    frame,
  );
  wipe(canvas, drawing[0], ry0, square[0].min(rx1), ry1, frame);
  wipe(canvas, square[2].max(rx0), ry0, drawing[2], ry1, frame);
}

/// A straight alpha pixel over another one. The frame of a product image
/// lays its colour under the drawing with it, and so does the PNG path.
pub(crate) fn over(under: Rgba<u8>, src: Rgba<u8>) -> Rgba<u8> {
  let (sa, da) = (src.0[3] as u32, under.0[3] as u32);
  if sa == 0 {
    return under;
  }
  if sa == 255 || da == 0 {
    return src;
  }
  let inv = 255 - sa;
  let out_a = sa + (da * inv + 127) / 255;
  let mix = |under: u8, src: u8| {
    ((src as u32 * sa + under as u32 * da * inv / 255 + out_a / 2) / out_a) as u8
  };
  Rgba([
    mix(under.0[0], src.0[0]),
    mix(under.0[1], src.0[1]),
    mix(under.0[2], src.0[2]),
    out_a as u8,
  ])
}

/// The square the corners are cut on: its centre, its half side and the arc
/// of the corner. One per render, read only.
#[derive(Clone, Copy)]
struct Corner {
  pub(crate) x: f32,
  pub(crate) y: f32,
  pub(crate) half: f32,
  pub(crate) r: f32,
  pub(crate) inner: f32,
  pub(crate) round: bool,
}

/// Straightens the alpha of the premultiplied pixels along the rows of the
/// square, cuts what lies outside its rounded corners and, for an opaque
/// icon, lays what is left over black; with a colour of the frame, lays
/// every pixel of the square over it. The rows of the square alone: what
/// the square leaves of the frame keeps the colour it was filled with from
/// the start. The whole work is one pass over the pixels and no extra
/// buffer.
fn finish(img: &mut RgbaImage, corner: Corner, opaque: bool, bg: Option<Rgba<u8>>, level: Level) {
  dispatch!(level, simd => finish_kernel(simd, img, corner, opaque, bg));
}

/// The alpha of the four pixels of a block, one per channel: byte 3 of each.
const ALPHA_LANE: [u8; 16] = [3, 3, 3, 3, 7, 7, 7, 7, 11, 11, 11, 11, 15, 15, 15, 15];

/// The lanes of the alpha channel in a `u16x8` of two pixels.
const ALPHA_BIT: u64 = 0b1000_1000;

#[inline(always)]
fn finish_kernel<S: Simd>(
  simd: S,
  img: &mut RgbaImage,
  corner: Corner,
  opaque: bool,
  bg: Option<Rgba<u8>>,
) {
  // The rows of the square alone, which lie wholly in the frame: its centre
  // sits at a whole offset plus its half side, so the bounds of the rows it
  // spans come out whole.
  let row_len = img.width() as usize * 4;
  let height = img.height() as f32;
  let from = (corner.y - corner.half).max(0.0) as usize;
  let to = (corner.y + corner.half).min(height) as usize;
  let row_li = row_len * from..row_len * to;
  for (y, row) in img.as_mut()[row_li].chunks_exact_mut(row_len).enumerate() {
    let y = y + from;
    if opaque {
      let (block_li, tail) = row.as_chunks_mut::<16>();
      for (at, block) in block_li.iter_mut().enumerate() {
        let x = at * 4;
        for (k, pixel) in block.as_chunks_mut::<4>().0.iter_mut().enumerate() {
          straight(pixel, x + k, y, &corner);
        }
        over_black(simd, block);
      }
      let x = block_li.len() * 4;
      for (k, pixel) in tail.as_chunks_mut::<4>().0.iter_mut().enumerate() {
        straight(pixel, x + k, y, &corner);
        over_black_pixel(pixel);
      }
    } else {
      for (x, pixel) in row.as_chunks_mut::<4>().0.iter_mut().enumerate() {
        straight(pixel, x, y, &corner);
        if let Some(bg) = bg {
          *pixel = over(bg, Rgba(*pixel)).0;
        }
      }
    }
  }
}

/// The part of `finish` that has no constant divisor: premultiplication undone
/// by the alpha of the pixel and the rounded corner.
#[inline(always)]
fn straight(pixel: &mut [u8; 4], x: usize, y: usize, corner: &Corner) {
  // tiny-skia keeps premultiplied pixels, a PNG wants straight ones.
  let a = pixel[3] as u32;
  if a != 0 && a != 255 {
    for channel in &mut pixel[..3] {
      *channel = ((*channel as u32 * 255 + a / 2) / a) as u8;
    }
  }
  if corner.round {
    let dx = ((x as f32 + 0.5) - corner.x).abs();
    let dy = ((y as f32 + 0.5) - corner.y).abs();
    // A pixel of the square alone is cut: what the square leaves of the
    // frame keeps the colour of the frame.
    if dx > corner.inner && dy > corner.inner && dx <= corner.half && dy <= corner.half {
      let (ox, oy) = (dx - corner.inner, dy - corner.inner);
      // One pixel of antialiasing along the arc.
      let cover = (corner.r + 0.5 - (ox * ox + oy * oy).sqrt()).clamp(0.0, 1.0);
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
    Look::new([0.25, 0.25, 0.5, 0.5], 0.1, "ffffff", 0.5).expect("a look");
    // A corner above the circle is the circle, not an error, and the key
    // keeps the corner it was clamped to.
    let round = Look::new([0.0, 0.0, 1.0, 1.0], 0.0, "", 7.0).expect("a clamped corner");
    assert_eq!(round.key()[20..24], 1.0f32.to_bits().to_le_bytes());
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
  fn finish_scalar(img: &mut RgbaImage, corner: Corner, opaque: bool, bg: Option<Rgba<u8>>) {
    let row_len = img.width() as usize * 4;
    let height = img.height() as f32;
    let from = (corner.y - corner.half).max(0.0) as usize;
    let to = (corner.y + corner.half).min(height) as usize;
    let row_li = row_len * from..row_len * to;
    for (y, row) in img.as_mut()[row_li].chunks_exact_mut(row_len).enumerate() {
      let y = y + from;
      for (x, pixel) in row.as_chunks_mut::<4>().0.iter_mut().enumerate() {
        let a = pixel[3] as u32;
        if a != 0 && a != 255 {
          for channel in &mut pixel[..3] {
            *channel = ((*channel as u32 * 255 + a / 2) / a) as u8;
          }
        }
        if corner.round {
          let dx = ((x as f32 + 0.5) - corner.x).abs();
          let dy = ((y as f32 + 0.5) - corner.y).abs();
          if dx > corner.inner && dy > corner.inner && dx <= corner.half && dy <= corner.half {
            let (ox, oy) = (dx - corner.inner, dy - corner.inner);
            let cover = (corner.r + 0.5 - (ox * ox + oy * oy).sqrt()).clamp(0.0, 1.0);
            if cover < 1.0 {
              pixel[3] = (a as f32 * cover).round() as u8;
            }
          }
        }
        if opaque {
          let a = pixel[3] as u32;
          for channel in &mut pixel[..3] {
            *channel = (*channel as u32 * a / 255) as u8;
          }
          pixel[3] = 255;
        } else if let Some(bg) = bg {
          let (sa, da) = (pixel[3] as u32, bg.0[3] as u32);
          if sa == 0 {
            *pixel = bg.0;
          } else if sa != 255 && da != 0 {
            let inv = 255 - sa;
            let out_a = sa + (da * inv + 127) / 255;
            for (channel, under) in pixel[..3].iter_mut().zip(bg.0) {
              *channel =
                ((*channel as u32 * sa + under as u32 * da * inv / 255 + out_a / 2) / out_a) as u8;
            }
            pixel[3] = out_a as u8;
          }
        }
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
      for (radius, opaque, bg) in [
        (0.0, false, None),
        (0.0, true, None),
        (0.5, false, None),
        (0.5, true, None),
        // A colour of the frame under the square.
        (0.5, false, Some(Rgba([255, 0, 0, 255]))),
        (0.5, false, Some(Rgba([10, 200, 30, 128]))),
      ] {
        let half = side as f32 / 2.0;
        let corner = Corner {
          x: half,
          y: half,
          half,
          r: radius * half,
          inner: half - radius * half,
          round: radius > 0.0,
        };
        for base in &case_li {
          let mut scalar = base.clone();
          finish_scalar(&mut scalar, corner, opaque, bg);
          for level in [Level::fallback(), Level::new()] {
            let mut dispatched = base.clone();
            finish(&mut dispatched, corner, opaque, bg, level);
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
      let half = side as f32 / 2.0;
      let corner = Corner {
        x: half,
        y: half,
        half,
        r: radius * half,
        inner: half - radius * half,
        round: radius > 0.0,
      };
      let mut scalar = base.clone();
      finish_scalar(&mut scalar, corner, opaque, None);
      for level in [Level::fallback(), Level::new()] {
        let mut dispatched = base.clone();
        finish(&mut dispatched, corner, opaque, None, level);
        assert_eq!(dispatched.as_raw(), scalar.as_raw());
      }
    }
  }

  #[test]
  fn a_square_off_the_centre_touches_its_pixels_alone() {
    // A square that sits off the centre of the canvas, as the square of a
    // product frame does: what it leaves of the canvas stays as it is, what
    // it covers loses its premultiplication and takes the corner and the
    // colour of the frame.
    let base = RgbaImage::from_fn(20, 20, |x, y| {
      Rgba([
        (x * 37 + y * 53) as u8,
        (x * 17 + y * 29) as u8,
        97,
        ((x * 7 + y * 3) | 3) as u8,
      ])
    });
    for corner in [
      Corner {
        x: 10.0,
        y: 10.0,
        half: 10.0,
        r: 5.0,
        inner: 5.0,
        round: true,
      },
      Corner {
        x: 12.0,
        y: 11.0,
        half: 5.0,
        r: 2.5,
        inner: 2.5,
        round: true,
      },
      Corner {
        x: 9.0,
        y: 14.0,
        half: 7.0,
        r: 7.0,
        inner: 0.0,
        round: true,
      },
      Corner {
        x: 6.0,
        y: 6.0,
        half: 14.0,
        r: 4.2,
        inner: 9.8,
        round: true,
      },
    ] {
      for bg in [
        None,
        Some(Rgba([255, 0, 0, 255])),
        Some(Rgba([0, 0, 255, 128])),
      ] {
        let mut scalar = base.clone();
        finish_scalar(&mut scalar, corner, false, bg);
        for level in [Level::fallback(), Level::new()] {
          let mut dispatched = base.clone();
          finish(&mut dispatched, corner, false, bg, level);
          assert_eq!(dispatched.as_raw(), scalar.as_raw());
        }
      }
    }
  }
}
