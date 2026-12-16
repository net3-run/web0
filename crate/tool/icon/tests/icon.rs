//! The icon sets and the product images against a real logo, in a temporary
//! directory: what a platform reads, and what a second run does.

use std::{
  env, fs,
  ops::Deref,
  path::{Path, PathBuf},
  process,
};

use image::{ExtendedColorType, ImageEncoder, Rgba, RgbaImage, codecs::png::PngEncoder};
use web0_icon::{
  Error, Logo, Look,
  platform::{self, LINUX_SIDE_LI, WIN_SIDE_LI},
  product::{Art, Fit, Frame, Png, WIN_BANNER_LI, installer, phone, splash, tray, tray_template},
};

const LOGO: &str = r##"<svg xmlns="http://www.w3.org/2000/svg" width="256" height="256">
  <circle cx="128" cy="128" r="96" fill="#1a73e8"/>
</svg>"##;

/// A logo of two bands, blue above red: it tells the vertical order of the
/// rows a DIB frame or a bitmap carries.
const BANDS: &str = r##"<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
  <rect x="10" y="10" width="80" height="35" fill="#1a73e8"/>
  <rect x="10" y="55" width="80" height="10" fill="#ff0000"/>
</svg>"##;

/// A logo whose only pixel is half transparent white.
const VEIL: &str = r##"<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
  <rect width="16" height="16" fill="#ffffff" fill-opacity="0.5"/>
</svg>"##;

/// A logo with a red dot at its centre, for the crop.
const MARK: &str = r##"<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">
  <rect x="28" y="28" width="8" height="8" fill="#ff0000"/>
</svg>"##;

const RED: Rgba<u8> = Rgba([255, 0, 0, 255]);
const BLUE: Rgba<u8> = Rgba([26, 115, 232, 255]);

/// The blocks of an `.icns` and the side of the PNG each holds.
const MAC_BLOCK_LI: [(&str, u32); 11] = [
  ("icp4", 16),
  ("icp5", 32),
  ("icp6", 64),
  ("ic07", 128),
  ("ic08", 256),
  ("ic09", 512),
  ("ic10", 1024),
  ("ic11", 32),
  ("ic12", 64),
  ("ic13", 256),
  ("ic14", 512),
];

/// A directory of its own, removed when the test ends.
struct Tmp(PathBuf);

impl Tmp {
  fn new(name: &str) -> Self {
    let dir = env::temp_dir().join(format!("web0_icon_{}_{}", process::id(), name));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).expect("a temporary directory");
    Self(dir)
  }
}

impl Deref for Tmp {
  type Target = Path;

  fn deref(&self) -> &Path {
    &self.0
  }
}

impl AsRef<Path> for Tmp {
  fn as_ref(&self) -> &Path {
    &self.0
  }
}

impl Drop for Tmp {
  fn drop(&mut self) {
    let _ = fs::remove_dir_all(&self.0);
  }
}

fn tmp(name: &str) -> Tmp {
  Tmp::new(name)
}

fn logo() -> Logo {
  Logo::parse(LOGO).expect("a logo")
}

fn look() -> Look {
  Look::new([0.0, 0.0, 1.0, 1.0], 0.1, "ffffff", 0.2).expect("a look")
}

fn le_u16(bytes: &[u8]) -> u16 {
  u16::from_le_bytes(bytes[..2].try_into().expect("two bytes"))
}

fn le_u32(bytes: &[u8]) -> u32 {
  u32::from_le_bytes(bytes[..4].try_into().expect("four bytes"))
}

fn be_u32(bytes: &[u8]) -> u32 {
  u32::from_be_bytes(bytes[..4].try_into().expect("four bytes"))
}

fn le_i32(bytes: &[u8]) -> i32 {
  i32::from_le_bytes(bytes[..4].try_into().expect("four bytes"))
}

/// The pixel of a DIB frame of an `.ico`: the rows come bottom up in BGRA.
fn dib_pixel(frame: &[u8], side: usize, x: usize, y: usize) -> [u8; 4] {
  let at = 40 + (side - 1 - y) * side * 4 + x * 4;
  let [b, g, r, a] = frame[at..at + 4].try_into().expect("a pixel");
  [r, g, b, a]
}

/// The side of a PNG file.
fn side(path: &Path) -> (u32, u32) {
  let img = image::open(path).unwrap_or_else(|err| panic!("{}: {err}", path.display()));
  (img.width(), img.height())
}

fn rgba(path: &Path) -> RgbaImage {
  image::open(path)
    .unwrap_or_else(|err| panic!("{}: {err}", path.display()))
    .to_rgba8()
}

/// Whether a pixel is a colour, within what a resample blurs a colour into
/// the one next to it.
fn is(pixel: &[u8; 4], color: Rgba<u8>) {
  for (got, want) in pixel.iter().zip(color.0) {
    assert!(got.abs_diff(want) <= 48, "{pixel:?} is not {:?}", color.0);
  }
}

#[test]
fn a_linux_set_is_the_sizes_rendered_one_by_one() {
  let dir = tmp("linux-serial");
  let logo = logo();
  let look = look();
  platform::linux(&dir, &logo, look, LOGO).expect("a theme");
  for side in LINUX_SIDE_LI {
    let img = logo.render(look, side, false).expect("a size");
    let mut want = Vec::new();
    PngEncoder::new(&mut want)
      .write_image(img.as_raw(), side, side, ExtendedColorType::Rgba8)
      .expect("a PNG");
    assert_eq!(
      fs::read(dir.join(format!("hicolor/{side}x{side}/apps/web0.png"))).expect("the file"),
      want
    );
  }
}

#[test]
fn the_mac_icon_is_an_icns_of_png_blocks() {
  let dir = tmp("mac");
  let path = platform::mac(&dir, &logo(), look()).expect("an icns");
  let bytes = fs::read(&path).expect("the file");
  assert_eq!(&bytes[..4], b"icns");
  // The lengths of an `.icns` are big endian.
  assert_eq!(be_u32(&bytes[4..]) as usize, bytes.len());
  // Walk the blocks: each one is a four letter kind, a length that fits and
  // a PNG of the side the kind names.
  let mut at = 8;
  let mut idx = 0;
  while at < bytes.len() {
    let (kind, side) = MAC_BLOCK_LI[idx];
    assert_eq!(&bytes[at..at + 4], kind.as_bytes());
    let len = be_u32(&bytes[at + 4..]) as usize;
    assert!(len >= 8 && at + len <= bytes.len(), "{kind} {len}");
    let img = image::load_from_memory(&bytes[at + 8..at + len]).expect("a PNG block");
    assert_eq!((img.width(), img.height()), (side, side), "{kind}");
    at += len;
    idx += 1;
  }
  assert_eq!(idx, MAC_BLOCK_LI.len());
  assert_eq!(at, bytes.len());
}

#[test]
fn the_win_icon_is_an_ico_of_a_dib_below_128_and_a_png_above() {
  let dir = tmp("win");
  let path = platform::win(&dir, &logo(), look()).expect("an ico");
  let bytes = fs::read(&path).expect("the file");
  assert_eq!(le_u16(&bytes[4..]) as usize, WIN_SIDE_LI.len());
  for (idx, side) in WIN_SIDE_LI.iter().enumerate() {
    let at = 6 + idx * 16;
    // 256 is written as 0 in its directory entry.
    assert_eq!(bytes[at] as u32, side & 0xff);
    let len = le_u32(&bytes[at + 8..]) as usize;
    let off = le_u32(&bytes[at + 12..]) as usize;
    assert!(len > 0 && off + len <= bytes.len());
    let frame = &bytes[off..off + len];
    if *side < 128 {
      // A DIB: the header carries twice the height, and a 32 bit pixel.
      let side = *side as usize;
      assert_eq!(le_i32(&frame[8..]), (side * 2) as i32);
      assert_eq!(le_u16(&frame[14..]), 32);
      // The logo in the middle, and the corner the roundness cuts away.
      assert_eq!(dib_pixel(frame, side, side / 2, side / 2), BLUE.0);
      assert!(dib_pixel(frame, side, 0, 0)[3] < 255);
      // From 32 on the corner is wholly transparent, and the AND mask marks
      // it: the rows of the mask come bottom up, so it is the first bit of
      // the last row.
      if side >= 32 {
        assert_eq!(dib_pixel(frame, side, 0, 0)[3], 0);
        let mask_stride = side.div_ceil(32) * 4;
        let mask_at = 40 + side * side * 4 + (side - 1) * mask_stride;
        assert_eq!(frame[mask_at] & 0x80, 0x80);
      }
    } else {
      let img = image::load_from_memory(frame).expect("a PNG frame");
      assert_eq!((img.width(), img.height()), (*side, *side), "frame {idx}");
    }
  }
}

#[test]
fn a_dib_frame_carries_its_rows_bottom_up() {
  let dir = tmp("dib");
  let bands = Logo::parse(BANDS).expect("a banded logo");
  platform::win(&dir, &bands, look()).expect("an ico");
  let bytes = fs::read(dir.join("AppIcon.ico")).expect("the ico");
  for idx in 0..le_u16(&bytes[4..]) as usize {
    let at = 6 + idx * 16;
    // A 256 frame is written as 0 in its directory entry.
    let edge = bytes[at] as u32;
    let side = if edge == 0 { 256 } else { edge as usize };
    if side >= 128 {
      continue;
    }
    let len = le_u32(&bytes[at + 8..]) as usize;
    let off = le_u32(&bytes[at + 12..]) as usize;
    let frame = &bytes[off..off + len];
    // The look fills the middle 80% of the icon with the canvas, so the blue
    // band lies around 30% of the side down and the red one around 58%.
    let blue_row = (side as f32 * 0.3) as usize;
    let red_row = (side as f32 * 0.58) as usize;
    // `dib_pixel` reads the rows bottom up, as the format wants.
    is(&dib_pixel(frame, side, side / 2, blue_row), BLUE);
    is(&dib_pixel(frame, side, side / 2, red_row), RED);
  }
}

#[test]
fn a_frame_without_pixels_is_an_error() {
  let dir = tmp("empty-frame");
  let err = splash(
    &dir,
    "x.png",
    Art::Logo(&logo()),
    Look::default(),
    Frame::cover(0, 8),
  )
  .expect_err("a frame without pixels");
  assert!(matches!(err, Error::Frame(0, 8)), "{err}");
  let src = tmp("empty-frame-src");
  RgbaImage::new(4, 4)
    .save(src.join("dot.png"))
    .expect("the png");
  let png = Png::open(src.join("dot.png")).expect("a png");
  let err = splash(
    &dir,
    "y.png",
    Art::Png(&png),
    Look::default(),
    Frame::new(0, 8),
  )
  .expect_err("a frame without pixels");
  assert!(matches!(err, Error::Frame(0, 8)), "{err}");
}

#[test]
fn a_broken_or_hand_edited_cache_draws_the_set_again() {
  let dir = tmp("cache-broken");
  let path = platform::mac(&dir, &logo(), look()).expect("an icns");
  fs::write(&path, b"stale").expect("the file");
  // A cache file that does not parse is no cache at all.
  fs::write(dir.join("icon-cache.json"), "{ not json").expect("the cache");
  platform::mac(&dir, &logo(), look()).expect("an icns again");
  assert_ne!(fs::read(&path).expect("the file"), b"stale");
  // Neither is one whose key belongs to another look.
  fs::write(dir.join("icon-cache.json"), "{\"mac\": \"0000\"}").expect("the cache");
  fs::write(&path, b"stale").expect("the file");
  platform::mac(&dir, &logo(), look()).expect("an icns again");
  assert_ne!(fs::read(&path).expect("the file"), b"stale");
}

#[test]
fn the_linux_theme_and_the_android_launcher_land_where_a_packer_looks() {
  let dir = tmp("linux");
  platform::linux(&dir, &logo(), look(), LOGO).expect("a theme");
  for side in LINUX_SIDE_LI {
    let path = dir.join(format!("hicolor/{side}x{side}/apps/web0.png"));
    assert!(path.is_file(), "{path:?}");
    assert_eq!(self::side(&path), (side, side));
  }
  assert!(dir.join("hicolor/scalable/apps/web0.svg").is_file());

  let dir = tmp("android");
  platform::android(&dir, &logo(), look()).expect("launcher icons");
  for density in ["mdpi", "hdpi", "xhdpi", "xxhdpi", "xxxhdpi"] {
    for name in [
      "ic_launcher.png",
      "ic_launcher_round.png",
      "ic_launcher_foreground.png",
    ] {
      let path = dir.join(format!("mipmap-{density}/{name}"));
      assert!(path.is_file(), "{path:?}");
    }
  }
  // The round launcher icon is a circle, the adaptive foreground is a 108 dp
  // canvas that leaves the margin of Android empty.
  let square = rgba(&dir.join("mipmap-xxxhdpi/ic_launcher.png"));
  let round = rgba(&dir.join("mipmap-xxxhdpi/ic_launcher_round.png"));
  assert_ne!(square.as_raw(), round.as_raw());
  assert_eq!(round.get_pixel(0, 0).0[3], 0);
  assert_eq!(round.get_pixel(96, 96).0, BLUE.0);
  let fore = rgba(&dir.join("mipmap-mdpi/ic_launcher_foreground.png"));
  assert_eq!(fore.dimensions(), (108, 108));
  assert_eq!(fore.get_pixel(0, 0).0[3], 0);

  let xml = fs::read_to_string(dir.join("mipmap-anydpi-v26/ic_launcher.xml")).expect("the xml");
  assert!(xml.contains("<adaptive-icon"));
  assert!(xml.contains("@mipmap/ic_launcher_foreground"));
  // The colour under the adaptive icon is the colour of the look.
  let color =
    fs::read_to_string(dir.join("values/ic_launcher_background.xml")).expect("the colour");
  assert!(color.contains("#FFFFFF"), "{color}");
}

#[test]
fn every_ios_slot_is_opaque_and_the_json_names_them() {
  let dir = tmp("ios/AppIcon.appiconset");
  let path = platform::ios(&dir, &logo(), look()).expect("an appiconset");
  assert_eq!(path, dir.to_path_buf());
  let json = fs::read_to_string(path.join("Contents.json")).expect("the json");
  assert_eq!(json.matches("\"filename\"").count(), 18);
  assert_eq!(json.matches("\"idiom\": \"iphone\"").count(), 8);
  assert_eq!(json.matches("\"idiom\": \"ipad\"").count(), 9);
  assert_eq!(json.matches("\"idiom\": \"ios-marketing\"").count(), 1);
  // Every file the JSON names is an RGB PNG without an alpha channel.
  let mut png_li = fs::read_dir(&*dir)
    .expect("the directory")
    .map(|entry| entry.expect("an entry").path())
    .filter(|path| path.extension().is_some_and(|ext| ext == "png"))
    .collect::<Vec<_>>();
  png_li.sort();
  assert_eq!(png_li.len(), 15);
  for path in png_li {
    let bytes = fs::read(&path).expect("a slot");
    assert_eq!(bytes[25], 2, "{path:?} carries an alpha channel");
    let img = image::load_from_memory(&bytes).expect("a PNG").to_rgba8();
    assert!(
      img.pixels().all(|p| p.0[3] == 255),
      "{path:?} is not opaque"
    );
  }
  assert!(json.contains("\"author\": \"web0\""));
  assert!(json.contains("Icon-1024.png"));
}

#[test]
fn a_second_run_leaves_the_files_alone_and_a_set_with_a_file_gone_is_drawn_again() {
  let dir = tmp("cache");
  let path = platform::mac(&dir, &logo(), look()).expect("an icns");
  let first = fs::read(&path).expect("the file");
  // The cache is written beside the outputs and holds the set.
  let cache = fs::read_to_string(dir.join("icon-cache.json")).expect("the cache");
  assert!(cache.contains("\"mac\""), "{cache}");
  // A hit does not touch the file: a stale one would stay stale.
  fs::write(&path, b"stale").expect("the file");
  platform::mac(&dir, &logo(), look()).expect("an icns again");
  assert_eq!(fs::read(&path).expect("the file"), b"stale");
  // A look that changes is a different key, so the file is written again.
  let other = Look::new([0.0, 0.0, 1.0, 1.0], 0.2, "ffffff", 0.2).expect("a look");
  platform::mac(&dir, &logo(), other).expect("an icns of another look");
  let changed = fs::read(&path).expect("the file");
  assert_ne!(changed, first);
  assert_ne!(changed, b"stale");
  // A file the cache still holds but that is gone is written again, and so is
  // the rest of a set that lost one of its files.
  fs::remove_file(&path).expect("the file");
  platform::mac(&dir, &logo(), other).expect("an icns of another look");
  assert_eq!(fs::read(&path).expect("the file"), changed);

  platform::linux(&dir, &logo(), look(), LOGO).expect("a theme");
  let gone = dir.join("hicolor/128x128/apps/web0.png");
  fs::remove_file(&gone).expect("the file");
  platform::linux(&dir, &logo(), look(), LOGO).expect("a theme again");
  assert!(gone.is_file());
}

#[test]
fn a_half_transparent_logo_keeps_its_colour() {
  let veil = Logo::parse(VEIL).expect("a veil");
  let img = veil
    .render(Look::default(), 8, false)
    .expect("a half transparent icon");
  let src = img.get_pixel(4, 4).0;
  assert!(src[..3].iter().all(|channel| *channel >= 250), "{src:?}");
  assert!((120..=135).contains(&src[3]), "{src:?}");

  let dir = tmp("alpha");
  let frame = Frame::new(8, 8);
  let path = splash(&dir, "veil.png", Art::Logo(&veil), Look::default(), frame).expect("a splash");
  let splash = rgba(&path);
  let pixel = splash.get_pixel(4, 4).0;
  assert!(
    pixel[..3].iter().all(|channel| *channel >= 250),
    "{pixel:?}"
  );
  assert!((120..=135).contains(&pixel[3]), "{pixel:?}");
}

#[test]
fn a_cover_crop_takes_the_centre_of_the_art() {
  let dir = tmp("cover");
  let mark = Logo::parse(MARK).expect("a mark");
  let frame = Frame::cover(64, 32);
  let path = splash(&dir, "cover.png", Art::Logo(&mark), Look::default(), frame).expect("a splash");
  let img = rgba(&path);
  // The art is twice the height of the frame: its middle row is the middle
  // row of the frame, not the first one.
  let centre = img.get_pixel(32, 16).0;
  assert_eq!(&centre[..3], &[255, 0, 0], "{centre:?}");
  assert_eq!(img.get_pixel(32, 8).0[3], 0);
}

#[test]
fn a_splash_fills_its_frame_and_the_tray_is_a_black_template() {
  let dir = tmp("product");
  let frame = Frame {
    bg: Some(Rgba([0, 0, 0, 255])),
    ..Frame::cover(64, 32)
  };
  let path = splash(&dir, "splash.png", Art::Logo(&logo()), look(), frame).expect("a splash");
  let img = rgba(&path);
  assert_eq!((img.width(), img.height()), (64, 32));
  // Cover fills the corners.
  assert_eq!(img.get_pixel(0, 0).0[3], 255);
  // Contain leaves the margins of a transparent frame alone.
  let frame = Frame::new(64, 32);
  let path = splash(&dir, "splash.png", Art::Logo(&logo()), look(), frame).expect("a splash");
  let img = rgba(&path);
  assert_eq!(img.get_pixel(0, 0).0[3], 0);
  assert_eq!(img.get_pixel(32, 16).0[3], 255);

  let path = tray_template(&dir, &logo(), look(), 22).expect("a tray icon");
  let tray = rgba(&path);
  assert!(tray.pixels().all(|p| p.0[..3] == [0, 0, 0]), "black");
  assert!(tray.pixels().any(|p| p.0[3] > 0), "the shape is there");
  // A template is the shape alone: no background, no rounded corners.
  assert_eq!(tray.get_pixel(0, 0).0[3], 0);
}

#[test]
fn a_png_is_resampled_into_its_frame_and_lies_under_a_set() {
  // A PNG of 8 by 4: red above, blue below.
  let src = tmp("png-src");
  let mut img = RgbaImage::new(8, 4);
  for (y, row) in img.rows_mut().enumerate() {
    for pixel in row {
      *pixel = if y < 2 { RED } else { BLUE };
    }
  }
  img.save(src.join("src.png")).expect("the png");
  let png = Png::open(src.join("src.png")).expect("a png");
  // The look of a logo does not reach a PNG.
  let look = Look::new([0.5, 0.5, 0.5, 0.5], 0.0, "ffffff", 0.5).expect("a look");
  let dir = tmp("png-frame");
  let frame = Frame::new(4, 16);
  let path = splash(&dir, "contain.png", Art::Png(&png), look, frame).expect("a splash");
  let img = rgba(&path);
  assert_eq!(img.dimensions(), (4, 16));
  is(&img.get_pixel(2, 7).0, RED);
  is(&img.get_pixel(2, 8).0, BLUE);
  assert_eq!(img.get_pixel(2, 0).0[3], 0);
  let path =
    splash(&dir, "cover.png", Art::Png(&png), look, Frame::cover(4, 16)).expect("a splash");
  let img = rgba(&path);
  // Cover keeps the height of the frame and cuts the sides: the top stays
  // red and the bottom blue, down to the corners.
  is(&img.get_pixel(2, 0).0, RED);
  is(&img.get_pixel(0, 15).0, BLUE);

  // The set of the phone: one splash per density, at the side of its screen.
  let dir = tmp("phone");
  let path = phone(&dir, Art::Png(&png), look, Fit::Contain, None).expect("the phone splash");
  assert_eq!(path, dir.to_path_buf());
  for (density, width, height) in [
    ("mdpi", 480, 800),
    ("hdpi", 720, 1280),
    ("xhdpi", 960, 1600),
    ("xxhdpi", 1440, 2560),
    ("xxxhdpi", 1920, 3200),
  ] {
    assert_eq!(
      side(&dir.join(format!("{density}.png"))),
      (width, height),
      "{density}"
    );
  }
  // Contain keeps the 2 to 1 of the PNG: 1920 by 960 in the middle of the
  // screen, so the red half is around the third of the height.
  let big = rgba(&dir.join("xxxhdpi.png"));
  is(&big.get_pixel(960, 1300).0, RED);
  is(&big.get_pixel(960, 1900).0, BLUE);
  assert_eq!(big.get_pixel(960, 0).0[3], 0);
  // A hit leaves the files alone; another PNG is another key.
  let out = dir.join("xxxhdpi.png");
  fs::write(&out, b"stale").expect("the file");
  phone(&dir, Art::Png(&png), look, Fit::Contain, None).expect("the phone splash again");
  assert_eq!(fs::read(&out).expect("the file"), b"stale");
  let mut img = RgbaImage::new(8, 4);
  for pixel in img.pixels_mut() {
    *pixel = RED;
  }
  img.save(src.join("other.png")).expect("the png");
  let other = Png::open(src.join("other.png")).expect("a png");
  phone(&dir, Art::Png(&other), look, Fit::Contain, None).expect("another phone splash");
  assert_ne!(fs::read(&out).expect("the file"), b"stale");
}

#[test]
fn the_tray_the_installer_art_and_the_dmg_background_land_where_a_packer_looks() {
  let dir = tmp("tray");
  let path = tray(&dir, &logo(), look()).expect("the tray icon");
  assert_eq!(path, dir.to_path_buf());
  for (name, px) in [
    ("tray-template.png", 22),
    ("tray-template@2x.png", 44),
    ("tray-22.png", 22),
    ("tray-48.png", 48),
  ] {
    assert_eq!(self::side(&dir.join(name)), (px, px), "{name}");
  }
  // The template is the black shape alone, the Linux icon keeps the colours.
  let template = rgba(&dir.join("tray-template.png"));
  assert_eq!(template.get_pixel(0, 0).0, [0; 4]);
  assert_eq!(template.get_pixel(11, 11).0, [0, 0, 0, 255]);
  let linux = rgba(&dir.join("tray-22.png"));
  assert_eq!(linux.get_pixel(11, 11).0, BLUE.0);
  // The `.ico` of Windows: the DIB frames of 16 and 32.
  let bytes = fs::read(dir.join("tray.ico")).expect("the ico");
  assert_eq!(le_u16(&bytes[4..]), 2);
  assert_eq!(bytes[6], 16);
  assert_eq!(bytes[22], 32);
  let off = le_u32(&bytes[18..]) as usize;
  let frame = &bytes[off..off + le_u32(&bytes[14..]) as usize];
  assert_eq!(dib_pixel(frame, 16, 8, 8), BLUE.0);

  let dir = tmp("installer");
  let art = Art::Logo(&logo());
  let path = installer(&dir, art, art, look()).expect("the installer art");
  assert_eq!(path, dir.to_path_buf());
  assert_eq!(side(&dir.join("dmg-background.png")), (1320, 800));
  for (name, (width, height)) in WIN_BANNER_LI {
    assert_eq!(
      side(&dir.join(format!("{name}.png"))),
      (width, height),
      "{name}"
    );
    // The BMP is 24 bit, and its first row is the bottom one: white in the
    // corner the art leaves, the logo one row above the middle.
    let bytes = fs::read(dir.join(format!("{name}.bmp"))).expect("a bmp");
    assert_eq!(&bytes[..2], b"BM");
    assert_eq!(le_u32(&bytes[10..]), 54);
    assert_eq!(le_i32(&bytes[18..]), width as i32);
    assert_eq!(le_i32(&bytes[22..]), height as i32);
    assert_eq!(le_u16(&bytes[28..]), 24);
    let stride = (width as usize * 3 + 3) & !3;
    assert_eq!(&bytes[54..57], &[255; 3]);
    let at = 54 + (height as usize - 1 - height as usize / 2) * stride + width as usize / 2 * 3;
    assert_eq!(&bytes[at..at + 3], &[232, 115, 26], "{name}");
  }
  // A hit leaves the files alone.
  let out = dir.join("win-top.bmp");
  fs::write(&out, b"stale").expect("the file");
  installer(&dir, art, art, look()).expect("the installer art again");
  assert_eq!(fs::read(&out).expect("the file"), b"stale");
}

#[test]
fn a_set_drawn_twice_rasters_to_the_same_bytes() {
  // The sizes of a set raster side by side: two parallel runs leave two
  // directories that agree file for file and byte for byte.
  let one = tmp("set-parallel-one");
  let two = tmp("set-parallel-two");
  let look = look();
  let art = Art::Logo(&logo());
  phone(&one, art, look, Fit::Cover, Some(RED)).expect("a phone set");
  phone(&two, art, look, Fit::Cover, Some(RED)).expect("a phone set");
  tray(&one, &logo(), look).expect("a tray set");
  tray(&two, &logo(), look).expect("a tray set");
  installer(&one, art, art, look).expect("an installer set");
  installer(&two, art, art, look).expect("an installer set");
  let name_li = ["mdpi", "hdpi", "xhdpi", "xxhdpi", "xxxhdpi"]
    .map(|density| format!("{density}.png"))
    .into_iter()
    .chain(
      [
        "tray-template.png",
        "tray-template@2x.png",
        "tray.ico",
        "tray-22.png",
        "tray-48.png",
        "dmg-background.png",
        "win-side.bmp",
        "win-side.png",
        "win-top.bmp",
        "win-top.png",
        "icon-cache.json",
      ]
      .map(str::to_string),
    );
  for name in name_li {
    assert_eq!(
      fs::read(one.join(&name)).expect("a file"),
      fs::read(two.join(&name)).expect("the file again"),
      "{name}"
    );
  }
}

/// A straight alpha pixel over another one, the mix the product draws with.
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

/// The plain walk of the whole frame the intersection algebra must answer:
/// every pixel asks the art whether it has one there and mixes, the way the
/// first implementation walked the canvas.
fn plain_fit(art: &RgbaImage, frame: Frame) -> RgbaImage {
  let mut out = match frame.bg {
    Some(color) => RgbaImage::from_pixel(frame.width, frame.height, color),
    None => RgbaImage::new(frame.width, frame.height),
  };
  let left = (frame.width as i64 - art.width() as i64) / 2;
  let top = (frame.height as i64 - art.height() as i64) / 2;
  for (x, y, pixel) in out.enumerate_pixels_mut() {
    let (sx, sy) = (x as i64 - left, y as i64 - top);
    if sx < 0 || sy < 0 || sx >= art.width() as i64 || sy >= art.height() as i64 {
      continue;
    }
    *pixel = over(*pixel, *art.get_pixel(sx as u32, sy as u32));
  }
  out
}

#[test]
fn the_fit_of_the_frame_is_the_plain_per_pixel_mix() {
  let dir = tmp("fit-reference");
  let logo = logo();
  let look = Look::default();
  // The art a frame is given, at the side `scaled` renders a logo at: contain
  // takes the smaller side of the frame, cover the larger.
  let art_of = |frame: Frame| {
    let side = match frame.fit {
      Fit::Contain => frame.width.min(frame.height),
      Fit::Cover => frame.width.max(frame.height),
    };
    logo.render(look, side, false).expect("an art")
  };
  for (name, frame) in [
    ("inside", Frame::new(32, 24)),
    ("exact", Frame::new(16, 16)),
    ("odd-margin", Frame::new(18, 25)),
    ("over-x", Frame::cover(8, 12)),
    ("over-y", Frame::cover(12, 8)),
    (
      "background",
      Frame {
        bg: Some(RED),
        ..Frame::cover(10, 33)
      },
    ),
  ] {
    let path =
      splash(&dir, &format!("{name}.png"), Art::Logo(&logo), look, frame).expect("a splash");
    let want = plain_fit(&art_of(frame), frame);
    let mut bytes = Vec::new();
    PngEncoder::new(&mut bytes)
      .write_image(
        want.as_raw(),
        want.width(),
        want.height(),
        ExtendedColorType::Rgba8,
      )
      .expect("a png");
    assert_eq!(fs::read(&path).expect("the file"), bytes, "{name}");
  }
}
