//! The images around an app that are not its icon: the splash, the tray icon
//! and the art of the installers.

use std::{
  borrow::Cow,
  fs,
  iter::once,
  path::{Path, PathBuf},
  thread,
};

use image::{
  Rgba, RgbaImage,
  imageops::{FilterType, resize},
};
use sha2::{Digest, Sha256};

use crate::{
  cache::{Cache, hex, key, logo_key, write},
  codec::{bmp, dib, ico, png},
  error::{Error, Result},
  svg::{Logo, Look},
};

/// How an image is fitted into a frame: `Contain` keeps the whole of it,
/// `Cover` fills the frame and crops what sticks out.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Fit {
  Contain,
  Cover,
}

/// The size of a product image, in pixels.
#[derive(Clone, Copy, Debug)]
pub struct Frame {
  pub width: u32,
  pub height: u32,
  pub fit: Fit,
  /// The colour under the art.
  pub bg: Option<Rgba<u8>>,
}

impl Frame {
  /// A frame that keeps the whole of the art.
  pub const fn new(width: u32, height: u32) -> Self {
    Self {
      width,
      height,
      fit: Fit::Contain,
      bg: None,
    }
  }

  /// A frame that the art fills.
  pub const fn cover(width: u32, height: u32) -> Self {
    Self {
      fit: Fit::Cover,
      ..Self::new(width, height)
    }
  }
}

/// A PNG read once, the source of a product image that is not drawn out of a
/// logo.
pub struct Png {
  img: RgbaImage,
  digest: String,
}

impl Png {
  /// Reads a PNG file.
  pub fn open(path: impl AsRef<Path>) -> Result<Self> {
    let data = fs::read(path)?;
    let img = image::load_from_memory(&data)?.to_rgba8();
    Ok(Self {
      img,
      digest: hex(&Sha256::digest(&data)),
    })
  }
}

/// What a product image is drawn out of.
#[derive(Clone, Copy)]
pub enum Art<'a> {
  /// The SVG through the look: its box, its margin, its colour and its
  /// corners.
  Logo(&'a Logo),
  /// The PNG as it is: the look does not touch it.
  Png(&'a Png),
}

impl Art<'_> {
  /// The key of a set drawn out of the art, with the look and the set.
  fn key(self, look: Look, tag: &[u8]) -> String {
    match self {
      Self::Logo(logo) => logo_key(logo, look, tag),
      Self::Png(png) => key(&[png.digest.as_bytes(), tag]),
    }
  }
}

/// The fit and the colour of a frame, as the bytes a key is made of.
fn style(fit: Fit, bg: Option<Rgba<u8>>) -> [u8; 5] {
  let mut out = [0; 5];
  out[0] = fit as u8;
  out[1..].copy_from_slice(&bg.map_or([0; 4], |color| color.0));
  out
}

/// The art at the scale of the frame, so that placing it is a copy: a logo is
/// rendered at the side the fit needs and never resampled, a PNG is resampled
/// once, with Lanczos.
fn scaled<'a>(art: Art<'a>, look: Look, frame: Frame) -> Result<Cow<'a, RgbaImage>> {
  let scale_of = |(w, h): (f32, f32)| {
    let (sx, sy) = (frame.width as f32 / w, frame.height as f32 / h);
    match frame.fit {
      Fit::Contain => sx.min(sy),
      Fit::Cover => sx.max(sy),
    }
  };
  Ok(match art {
    Art::Logo(logo) => {
      // The side the fit needs: as large as the frame takes, and no larger.
      let side = match frame.fit {
        Fit::Contain => frame.width.min(frame.height),
        Fit::Cover => frame.width.max(frame.height),
      };
      Cow::Owned(logo.render(look, side, false)?)
    }
    Art::Png(png) => {
      let (w, h) = png.img.dimensions();
      let scale = scale_of((w as f32, h as f32));
      if (scale - 1.0).abs() <= f32::EPSILON {
        return Ok(Cow::Borrowed(&png.img));
      }
      // A side can round away to nothing when the frame is far smaller than
      // the PNG: one pixel is the least there is.
      let side = |len: u32| ((len as f32 * scale).round() as u32).max(1);
      Cow::Owned(resize(&png.img, side(w), side(h), FilterType::Lanczos3))
    }
  })
}

/// A straight alpha pixel over another one.
fn over(under: Rgba<u8>, src: Rgba<u8>) -> Rgba<u8> {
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

/// Lays the art over the frame, its centre on the centre of the frame: what
/// sticks out is cut, and what the art leaves empty keeps the colour of the
/// frame. The art already has the scale of the frame.
fn fit(art: &RgbaImage, frame: Frame) -> RgbaImage {
  let mut out = match frame.bg {
    Some(color) => RgbaImage::from_pixel(frame.width, frame.height, color),
    None => RgbaImage::new(frame.width, frame.height),
  };
  // Negative when a cover crop is wider than the frame: the art overflows on
  // both sides so that its centre stays the centre of the frame.
  let left = (frame.width as i64 - art.width() as i64) / 2;
  let top = (frame.height as i64 - art.height() as i64) / 2;
  // The rectangle the frame and the art share, in the coordinates of the
  // frame: what lies outside either one keeps the colour of the frame, and
  // no pixel of it is ever visited.
  let (x0, y0) = (left.max(0), top.max(0));
  let (x1, y1) = (
    (left + art.width() as i64).min(frame.width as i64),
    (top + art.height() as i64).min(frame.height as i64),
  );
  let (col_count, row_count) = ((x1 - x0) as usize, (y1 - y0) as usize);
  // The art rows run at the distance of the frame from the edges of the art.
  let (at, from_top) = ((x0 - left) as usize, (y0 - top) as usize);
  for (out_row, src_row) in out
    .rows_mut()
    .skip(y0 as usize)
    .zip(art.rows().skip(from_top))
    .take(row_count)
  {
    for (pixel, src) in out_row
      .skip(x0 as usize)
      .zip(src_row.skip(at).take(col_count))
    {
      *pixel = over(*pixel, *src);
    }
  }
  out
}

/// The art in the frame.
fn draw(art: Art, look: Look, frame: Frame) -> Result<RgbaImage> {
  // An image buffer of no pixels is a panic in the `image` crate, so a frame
  // with an empty side is turned away first.
  if frame.width == 0 || frame.height == 0 {
    return Err(Error::Frame(frame.width, frame.height));
  }
  let scaled = scaled(art, look, frame)?;
  Ok(fit(&scaled, frame))
}

/// Writes `name` in `dir`: the art drawn into the frame.
pub fn splash(
  dir: impl AsRef<Path>,
  name: &str,
  art: Art,
  look: Look,
  frame: Frame,
) -> Result<PathBuf> {
  let dir = dir.as_ref();
  write(dir, name, &png(&draw(art, look, frame)?)?)
}

/// The splash of an Android phone, portrait: the density and the side of the
/// screen.
const PHONE_LI: [(&str, u32, u32); 5] = [
  ("mdpi", 480, 800),
  ("hdpi", 720, 1280),
  ("xhdpi", 960, 1600),
  ("xxhdpi", 1440, 2560),
  ("xxxhdpi", 1920, 3200),
];

/// The splash of an Android phone in `dir`, portrait: `mdpi.png` to
/// `xxxhdpi.png`, at the side of the screen of each density, the art fitted
/// into it over `bg`.
pub fn phone(
  dir: impl AsRef<Path>,
  art: Art,
  look: Look,
  fit: Fit,
  bg: Option<Rgba<u8>>,
) -> Result<PathBuf> {
  let dir = dir.as_ref();
  let mut cache = Cache::load(dir);
  let tag = [b"phone".as_slice(), &style(fit, bg)].concat();
  let key = art.key(look, &tag);
  let file_li = PHONE_LI
    .iter()
    .map(|(density, ..)| dir.join(format!("{density}.png")))
    .collect::<Vec<_>>();
  if cache.fresh("phone", &key, &file_li) {
    return Ok(dir.to_path_buf());
  }
  // The sizes raster and encode side by side; the files land in the order of
  // the table, whichever thread came first.
  let png_li = thread::scope(|scope| -> Vec<Result<Vec<u8>>> {
    let encode_li: Vec<_> = PHONE_LI
      .iter()
      .map(|&(_, width, height)| {
        let frame = Frame {
          width,
          height,
          fit,
          bg,
        };
        scope.spawn(move || png(&draw(art, look, frame)?))
      })
      .collect();
    encode_li
      .into_iter()
      .map(|encode| encode.join().expect("an encode does not panic"))
      .collect()
  });
  for (bytes, (density, ..)) in png_li.into_iter().zip(PHONE_LI) {
    write(dir, &format!("{density}.png"), &bytes?)?;
  }
  cache.keep("phone", &key)?;
  Ok(dir.to_path_buf())
}

/// The macOS template image: the shape in black, the alpha channel keeps the
/// edges, and the system tints it. A template is the shape alone, so the
/// background and the corners of the look are dropped.
fn template(logo: &Logo, look: Look, side: u32) -> Result<RgbaImage> {
  let look = Look {
    bg: None,
    radius: 0.0,
    ..look
  };
  let mut img = logo.render(look, side, false)?;
  for pixel in img.pixels_mut() {
    let alpha = pixel.0[3];
    pixel.0 = [0, 0, 0, alpha];
  }
  Ok(img)
}

/// The file of the template of macOS at 1x.
const TRAY_TEMPLATE: &str = "tray-template.png";

/// Writes `name` in `dir`: the template image of macOS at `side` pixels.
fn write_template(dir: &Path, name: &str, logo: &Logo, look: Look, side: u32) -> Result<PathBuf> {
  write(dir, name, &png(&template(logo, look, side)?)?)
}

/// Writes `tray-template.png` in `dir`: the template image of macOS at `side`
/// pixels.
pub fn tray_template(dir: impl AsRef<Path>, logo: &Logo, look: Look, side: u32) -> Result<PathBuf> {
  write_template(dir.as_ref(), TRAY_TEMPLATE, logo, look, side)
}

/// The side of the template in the menu bar of macOS, in points.
const TRAY_SIDE: u32 = 22;

/// The sides of the Windows tray icon.
const TRAY_WIN_SIDE_LI: [u32; 2] = [16, 32];

/// The sides of the Linux tray icon.
const TRAY_LINUX_SIDE_LI: [u32; 2] = [22, 48];

/// The files of the tray set: the two templates, the `.ico`, the two PNG.
const TRAY_FILE_LI: [&str; 5] = [
  TRAY_TEMPLATE,
  "tray-template@2x.png",
  "tray.ico",
  "tray-22.png",
  "tray-48.png",
];

/// The tray icon of the three desktops, out of the `tray_icon` logo: the
/// template of macOS at 1x and 2x, the `.ico` of Windows with 16 and 32, and
/// the PNG of Linux with 22 and 48. A tray icon is the shape alone: the
/// background and the corners of the look are dropped. macOS tints its
/// template, the other two show the colours of the logo.
pub fn tray(dir: impl AsRef<Path>, logo: &Logo, look: Look) -> Result<PathBuf> {
  let dir = dir.as_ref();
  let mut cache = Cache::load(dir);
  let key = logo_key(logo, look, b"tray");
  let file_li = TRAY_FILE_LI
    .iter()
    .map(|name| dir.join(name))
    .collect::<Vec<_>>();
  if cache.fresh("tray", &key, &file_li) {
    return Ok(dir.to_path_buf());
  }
  let shape = Look {
    bg: None,
    radius: 0.0,
    ..look
  };
  // The five files raster and encode side by side, then land in the order of
  // `TRAY_FILE_LI`, whichever thread came first; the frames of the `.ico`
  // keep their own order, the small side first.
  let png_li = thread::scope(|scope| -> [Result<Vec<u8>>; TRAY_FILE_LI.len()] {
    let encode_li = [
      scope.spawn(|| png(&template(logo, shape, TRAY_SIDE)?)),
      scope.spawn(|| png(&template(logo, shape, TRAY_SIDE * 2)?)),
      scope.spawn(|| {
        let (small, large) = (TRAY_WIN_SIDE_LI[0], TRAY_WIN_SIDE_LI[1]);
        let frame_li = [
          (small, dib(&logo.render(shape, small, false)?)),
          (large, dib(&logo.render(shape, large, false)?)),
        ];
        Ok(ico(&frame_li))
      }),
      scope.spawn(|| png(&logo.render(shape, TRAY_LINUX_SIDE_LI[0], false)?)),
      scope.spawn(|| png(&logo.render(shape, TRAY_LINUX_SIDE_LI[1], false)?)),
    ];
    encode_li.map(|encode| encode.join().expect("an encode does not panic"))
  });
  for (bytes, name) in png_li.into_iter().zip(TRAY_FILE_LI) {
    write(dir, name, &bytes?)?;
  }
  cache.keep("tray", &key)?;
  Ok(dir.to_path_buf())
}

/// The background of a `.dmg`: the 660 by 400 points of its window at Retina.
pub const DMG: (u32, u32) = (1320, 800);

/// The images of a Windows installer: the name without its extension and the
/// side. The side image is `WizardImageFile` of Inno Setup and the welcome
/// bitmap of NSIS, the top one is `WizardSmallImageFile`, at 96 dpi.
pub const WIN_BANNER_LI: [(&str, (u32, u32)); 2] =
  [("win-side", (164, 314)), ("win-top", (55, 58))];

/// The file of the `.dmg` background.
const DMG_FILE: &str = "dmg-background.png";

/// Every file of the installer set under `dir`.
fn installer_file_li(dir: &Path) -> Vec<PathBuf> {
  once(dir.join(DMG_FILE))
    .chain(WIN_BANNER_LI.iter().flat_map(|(name, _)| {
      [
        dir.join(format!("{name}.bmp")),
        dir.join(format!("{name}.png")),
      ]
    }))
    .collect()
}

/// The files one image of a set encodes into: their names and their bytes.
type Encoded = Vec<(String, Vec<u8>)>;

/// The art of the installers in `dir`: the background of a macOS `.dmg` at
/// Retina, and the side and the top image of a Windows installer, each one as
/// a BMP for the kits that take a bitmap and as a PNG. The art covers its
/// image; what it leaves transparent is white in a BMP.
pub fn installer(dir: impl AsRef<Path>, dmg: Art, win: Art, look: Look) -> Result<PathBuf> {
  let dir = dir.as_ref();
  let mut cache = Cache::load(dir);
  let dmg_key = dmg.key(look, b"dmg");
  let win_key = win.key(look, b"win");
  let key = key(&[dmg_key.as_bytes(), win_key.as_bytes()]);
  if cache.fresh("installer", &key, &installer_file_li(dir)) {
    return Ok(dir.to_path_buf());
  }
  // The three images raster side by side, then land in the order of the set:
  // the background first, then the banners, each with its bitmap before its
  // PNG.
  let set_li = thread::scope(|scope| -> Vec<Result<Encoded>> {
    let mut encode_li = Vec::with_capacity(1 + WIN_BANNER_LI.len());
    encode_li.push(scope.spawn(move || -> Result<Encoded> {
      let img = draw(dmg, look, Frame::cover(DMG.0, DMG.1))?;
      Ok(vec![(DMG_FILE.into(), png(&img)?)])
    }));
    for (name, (width, height)) in WIN_BANNER_LI {
      encode_li.push(scope.spawn(move || -> Result<Encoded> {
        // One draw serves the bitmap and the PNG of a banner.
        let img = draw(win, look, Frame::cover(width, height))?;
        let png = png(&img)?;
        Ok(vec![
          (format!("{name}.bmp"), bmp(&img)),
          (format!("{name}.png"), png),
        ])
      }));
    }
    encode_li
      .into_iter()
      .map(|encode| encode.join().expect("an encode does not panic"))
      .collect()
  });
  for set in set_li {
    for (name, bytes) in set? {
      write(dir, &name, &bytes)?;
    }
  }
  cache.keep("installer", &key)?;
  Ok(dir.to_path_buf())
}
