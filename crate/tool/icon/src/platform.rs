//! The icon sets of the five platforms, written into a directory of the
//! project. A set whose inputs did not change is not rendered again: the
//! `icon-cache.json` beside the outputs remembers the key of each set.

use std::{
  iter::once,
  path::{Path, PathBuf},
  sync::atomic::{AtomicUsize, Ordering},
  thread,
};

use image::Rgba;
use sha2::{Digest, Sha256};

use crate::{
  cache::{Cache, logo_key, write},
  codec::{dib, icns, ico, png, png_rgb},
  error::Result,
  svg::{Logo, Look},
};

/// The colour under an icon that must be opaque but names none.
const WHITE: Rgba<u8> = Rgba([255, 255, 255, 255]);

/// The macOS icon set: the blocks of an `.icns` and the side of the PNG each
/// holds.
const MAC_BLOCK_LI: [(&str, u32); 7] = [
  ("icp4", 16),
  ("icp5", 32),
  ("icp6", 64),
  ("ic07", 128),
  ("ic08", 256),
  ("ic09", 512),
  ("ic10", 1024),
];

/// The Retina blocks of the `.icns`, each the PNG of the base block at the
/// side it names: `ic11` is 32, `ic12` 64, `ic13` 256, `ic14` 512.
const MAC_RETINA_LI: [(&str, u32); 4] = [("ic11", 32), ("ic12", 64), ("ic13", 256), ("ic14", 512)];

/// The Windows icon set: the sizes of a multi-resolution `.ico`.
pub const WIN_SIDE_LI: [u32; 7] = [16, 24, 32, 48, 64, 128, 256];

/// From this side on a frame of an `.ico` is a PNG; below it a DIB, which
/// every Windows reads at every size.
const WIN_PNG_MIN: u32 = 128;

/// The Linux icon set: the sizes of a `hicolor` theme.
pub const LINUX_SIDE_LI: [u32; 7] = [16, 32, 48, 64, 128, 256, 512];

/// The Android launcher icons, one per density: the launcher side, and the
/// 108 dp side of the adaptive foreground at that density.
const ANDROID_SHOT_LI: [(&str, u32, u32); 5] = [
  ("mdpi", 48, 108),
  ("hdpi", 72, 162),
  ("xhdpi", 96, 216),
  ("xxhdpi", 144, 324),
  ("xxxhdpi", 192, 432),
];

/// The PNG the adaptive foreground of Android leaves around the logo: the
/// system shows a circle of 66 dp out of the 108 dp canvas.
const ANDROID_SAFE_PAD: f32 = 0.17;

/// A launcher icon of Android, in the folder of its density.
const ANDROID_PNG_LI: [&str; 3] = [
  "ic_launcher.png",
  "ic_launcher_round.png",
  "ic_launcher_foreground.png",
];

/// The entries of Android that are not PNG: the colour under the adaptive
/// icon, and the icon itself for the two launchers.
const ANDROID_XML_LI: [&str; 3] = [
  "values/ic_launcher_background.xml",
  "mipmap-anydpi-v26/ic_launcher.xml",
  "mipmap-anydpi-v26/ic_launcher_round.xml",
];

/// The unique PNG files of `AppIcon.appiconset`: the file name and its side.
const IOS_FILE_LI: [(&str, u32); 15] = [
  ("Icon-20@2x", 40),
  ("Icon-20@3x", 60),
  ("Icon-29@2x", 58),
  ("Icon-29@3x", 87),
  ("Icon-40@2x", 80),
  ("Icon-40@3x", 120),
  ("Icon-60@2x", 120),
  ("Icon-60@3x", 180),
  ("Icon-20", 20),
  ("Icon-29", 29),
  ("Icon-40", 40),
  ("Icon-76", 76),
  ("Icon-76@2x", 152),
  ("Icon-83.5@2x", 167),
  ("Icon-1024", 1024),
];

/// Every slot of `Contents.json`: the file, the idiom, the size and the
/// scale. The iPad shares the small sides with the iPhone, so one file can
/// serve two slots.
const IOS_SLOT_LI: [(&str, &str, &str, &str); 18] = [
  ("Icon-20@2x", "iphone", "20x20", "2x"),
  ("Icon-20@3x", "iphone", "20x20", "3x"),
  ("Icon-29@2x", "iphone", "29x29", "2x"),
  ("Icon-29@3x", "iphone", "29x29", "3x"),
  ("Icon-40@2x", "iphone", "40x40", "2x"),
  ("Icon-40@3x", "iphone", "40x40", "3x"),
  ("Icon-60@2x", "iphone", "60x60", "2x"),
  ("Icon-60@3x", "iphone", "60x60", "3x"),
  ("Icon-20", "ipad", "20x20", "1x"),
  ("Icon-20@2x", "ipad", "20x20", "2x"),
  ("Icon-29", "ipad", "29x29", "1x"),
  ("Icon-29@2x", "ipad", "29x29", "2x"),
  ("Icon-40", "ipad", "40x40", "1x"),
  ("Icon-40@2x", "ipad", "40x40", "2x"),
  ("Icon-76", "ipad", "76x76", "1x"),
  ("Icon-76@2x", "ipad", "76x76", "2x"),
  ("Icon-83.5@2x", "ipad", "83.5x83.5", "2x"),
  ("Icon-1024", "ios-marketing", "1024x1024", "1x"),
];

/// One set of files: its name in the cache and the files it is made of.
#[derive(Clone, Copy)]
enum Set {
  Mac,
  Win,
  Linux,
  Android,
  Ios,
}

impl Set {
  /// The name of the set in the cache.
  fn tag(self) -> &'static str {
    match self {
      Self::Mac => "mac",
      Self::Win => "win",
      Self::Linux => "linux",
      Self::Android => "android",
      Self::Ios => "ios",
    }
  }

  /// Every file of the set under `dir`. The cache checks them all before it
  /// skips the set, so one deleted file draws the whole set again.
  fn file_li(self, dir: &Path) -> Vec<PathBuf> {
    match self {
      Self::Mac => vec![dir.join("AppIcon.icns")],
      Self::Win => vec![dir.join("AppIcon.ico")],
      Self::Linux => LINUX_SIDE_LI
        .iter()
        .map(|side| dir.join(format!("hicolor/{side}x{side}/apps/web0.png")))
        .chain(once(dir.join("hicolor/scalable/apps/web0.svg")))
        .collect(),
      Self::Android => ANDROID_SHOT_LI
        .iter()
        .flat_map(|(density, ..)| {
          ANDROID_PNG_LI
            .iter()
            .map(move |name| dir.join(format!("mipmap-{density}/{name}")))
        })
        .chain(ANDROID_XML_LI.iter().map(|name| dir.join(name)))
        .collect(),
      Self::Ios => IOS_FILE_LI
        .iter()
        .map(|(name, _)| dir.join(format!("{name}.png")))
        .chain(once(dir.join("Contents.json")))
        .collect(),
    }
  }
}

/// Whether `set` under `dir` is the one `key` makes, every file of it in
/// place.
fn fresh(cache: &Cache, set: Set, dir: &Path, key: &str) -> bool {
  cache.fresh(set.tag(), key, &set.file_li(dir))
}

/// The pixels below which spawning the threads costs more than it saves.
const PAR_MIN: u64 = 1 << 16;

/// The pixels of an icon of `side`.
fn square(side: u32) -> u64 {
  u64::from(side) * u64::from(side)
}

/// `work` over `item_li`, the results in the order of the items, on the cores.
/// `pixel` is the work of the whole set in pixels: a set below `PAR_MIN` stays
/// on the calling thread, and so does one whose items fit one thread.
fn par_map<T: Send, U: Sync>(item_li: &[U], pixel: u64, work: impl Fn(&U) -> T + Sync) -> Vec<T> {
  let thread_n = thread::available_parallelism()
    .map_or(1, |cpu| cpu.get())
    .min(item_li.len());
  if thread_n < 2 || pixel < PAR_MIN {
    return item_li.iter().map(work).collect();
  }
  // One item at a time: the sides of a set grow, so the thread that finished
  // a small one goes on with a large one.
  let next = AtomicUsize::new(0);
  let mut out = thread::scope(|scope| {
    let handle_li = (0..thread_n)
      .map(|_| {
        let (next, item_li, work) = (&next, item_li, &work);
        scope.spawn(move || {
          let mut out = Vec::new();
          loop {
            let at = next.fetch_add(1, Ordering::Relaxed);
            let Some(item) = item_li.get(at) else {
              break;
            };
            out.push((at, work(item)));
          }
          out
        })
      })
      .collect::<Vec<_>>();
    handle_li
      .into_iter()
      .flat_map(|handle| handle.join().expect("a render thread"))
      .collect::<Vec<_>>()
  });
  out.sort_unstable_by_key(|(at, _)| *at);
  out.into_iter().map(|(_, value)| value).collect()
}

/// The `.icns` of macOS: a header and a block per shot, each a PNG, the
/// Retina blocks repeating the PNG of the block at the same side.
pub fn mac(dir: impl AsRef<Path>, logo: &Logo, look: Look) -> Result<PathBuf> {
  let dir = dir.as_ref();
  let mut cache = Cache::load(dir);
  let key = logo_key(logo, look, Set::Mac.tag().as_bytes());
  if fresh(&cache, Set::Mac, dir, &key) {
    return Ok(dir.join("AppIcon.icns"));
  }
  let pixel = MAC_BLOCK_LI.iter().map(|(_, side)| square(*side)).sum();
  let png_li = par_map(&MAC_BLOCK_LI, pixel, |(_, side)| -> Result<Vec<u8>> {
    png(&logo.render(look, *side, false)?)
  })
  .into_iter()
  .collect::<Result<Vec<_>>>()?;
  let mut block_li = Vec::with_capacity(MAC_BLOCK_LI.len() + MAC_RETINA_LI.len());
  for ((kind, _), data) in MAC_BLOCK_LI.iter().zip(&png_li) {
    block_li.push((*kind, data.as_slice()));
  }
  for (kind, side) in MAC_RETINA_LI {
    // A Retina block repeats the PNG of the base block at its side.
    let data = MAC_BLOCK_LI
      .iter()
      .zip(&png_li)
      .find(|((_, at), _)| *at == side)
      .expect("every retina side names a base block")
      .1;
    block_li.push((kind, data.as_slice()));
  }
  let path = write(dir, "AppIcon.icns", &icns(&block_li))?;
  cache.keep(Set::Mac.tag(), &key)?;
  Ok(path)
}

/// The `.ico` of Windows: a directory of frames, the largest last. A frame
/// below 128 is a DIB, the rest are PNG.
pub fn win(dir: impl AsRef<Path>, logo: &Logo, look: Look) -> Result<PathBuf> {
  let dir = dir.as_ref();
  let mut cache = Cache::load(dir);
  let key = logo_key(logo, look, Set::Win.tag().as_bytes());
  if fresh(&cache, Set::Win, dir, &key) {
    return Ok(dir.join("AppIcon.ico"));
  }
  let pixel = WIN_SIDE_LI.iter().map(|side| square(*side)).sum();
  let frame_li = par_map(&WIN_SIDE_LI, pixel, |side| -> Result<(u32, Vec<u8>)> {
    let img = logo.render(look, *side, false)?;
    let data = if *side < WIN_PNG_MIN {
      dib(&img)
    } else {
      png(&img)?
    };
    Ok((*side, data))
  })
  .into_iter()
  .collect::<Result<Vec<_>>>()?;
  let path = write(dir, "AppIcon.ico", &ico(&frame_li))?;
  cache.keep(Set::Win.tag(), &key)?;
  Ok(path)
}

/// The `hicolor` theme of Linux: a PNG per size and the SVG itself.
pub fn linux(dir: impl AsRef<Path>, logo: &Logo, look: Look, svg_text: &str) -> Result<PathBuf> {
  let dir = dir.as_ref();
  let mut cache = Cache::load(dir);
  // The copy of the SVG is written as it is given, so it is a part of the key
  // of its own.
  let tag = [
    Set::Linux.tag().as_bytes(),
    Sha256::digest(svg_text.as_bytes()).as_slice(),
  ]
  .concat();
  let key = logo_key(logo, look, &tag);
  if fresh(&cache, Set::Linux, dir, &key) {
    return Ok(dir.join("hicolor"));
  }
  let pixel = LINUX_SIDE_LI.iter().map(|side| square(*side)).sum();
  let png_li = par_map(&LINUX_SIDE_LI, pixel, |side| -> Result<(u32, Vec<u8>)> {
    Ok((*side, png(&logo.render(look, *side, false)?)?))
  })
  .into_iter()
  .collect::<Result<Vec<_>>>()?;
  for (side, data) in png_li {
    write(dir, &format!("hicolor/{side}x{side}/apps/web0.png"), &data)?;
  }
  write(dir, "hicolor/scalable/apps/web0.svg", svg_text.as_bytes())?;
  cache.keep(Set::Linux.tag(), &key)?;
  Ok(dir.join("hicolor"))
}

/// The launcher icons of Android: the square and the round one per density,
/// the adaptive foreground, the colour under it and the `anydpi-v26` entries.
pub fn android(dir: impl AsRef<Path>, logo: &Logo, look: Look) -> Result<PathBuf> {
  let dir = dir.as_ref();
  let mut cache = Cache::load(dir);
  let key = logo_key(logo, look, Set::Android.tag().as_bytes());
  if fresh(&cache, Set::Android, dir, &key) {
    return Ok(dir.join("mipmap-mdpi"));
  }
  // The adaptive icon keeps the logo inside the circle the system shows out
  // of its 108 dp canvas, and carries no background and no corner of its
  // own: the layer under it is the colour.
  let adaptive = Look {
    pad: look.pad.max(ANDROID_SAFE_PAD),
    bg: None,
    radius: 0.0,
    ..look
  };
  // A launcher without adaptive icons shows the round one clipped to a
  // circle.
  let round = Look {
    radius: 1.0,
    ..look
  };
  let pixel = ANDROID_SHOT_LI
    .iter()
    .map(|(_, side, fore)| 2 * square(*side) + square(*fore))
    .sum();
  let shot_li = ANDROID_SHOT_LI
    .iter()
    .flat_map(|(density, side, fore)| {
      [
        (*density, ANDROID_PNG_LI[0], look, *side),
        (*density, ANDROID_PNG_LI[1], round, *side),
        (*density, ANDROID_PNG_LI[2], adaptive, *fore),
      ]
    })
    .collect::<Vec<_>>();
  let file_li = par_map(
    &shot_li,
    pixel,
    |(density, name, look, side)| -> Result<(String, &'static str, Vec<u8>)> {
      Ok((
        format!("mipmap-{density}"),
        *name,
        png(&logo.render(*look, *side, false)?)?,
      ))
    },
  )
  .into_iter()
  .collect::<Result<Vec<_>>>()?;
  for (folder, name, data) in file_li {
    write(dir, &format!("{folder}/{name}"), &data)?;
  }
  // Android wants the colour of the background layer as a resource.
  let [r, g, b, _] = look.bg.unwrap_or(WHITE).0;
  let color = format!(
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<resources>\n  <color name=\"ic_launcher_background\">#{r:02X}{g:02X}{b:02X}</color>\n</resources>\n"
  );
  write(dir, ANDROID_XML_LI[0], color.as_bytes())?;
  // Both launchers are the same adaptive icon.
  let adaptive_icon = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<adaptive-icon xmlns:android=\"http://schemas.android.com/apk/res/android\">\n  <background android:drawable=\"@color/ic_launcher_background\" />\n  <foreground android:drawable=\"@mipmap/ic_launcher_foreground\" />\n</adaptive-icon>\n";
  for name in &ANDROID_XML_LI[1..] {
    write(dir, name, adaptive_icon.as_bytes())?;
  }
  cache.keep(Set::Android.tag(), &key)?;
  Ok(dir.join("mipmap-mdpi"))
}

/// The `AppIcon.appiconset` of iOS: every slot opaque, and the `Contents.json`
/// that names them.
pub fn ios(dir: impl AsRef<Path>, logo: &Logo, look: Look) -> Result<PathBuf> {
  let dir = dir.as_ref();
  let mut cache = Cache::load(dir);
  let key = logo_key(logo, look, Set::Ios.tag().as_bytes());
  if fresh(&cache, Set::Ios, dir, &key) {
    return Ok(dir.to_path_buf());
  }
  // App Store icons carry no alpha: the transparent part becomes the colour
  // of the look, white when there is none, and the system rounds the corners
  // itself.
  let bg = look.bg.unwrap_or(WHITE);
  let ios_look = Look {
    bg: Some(bg),
    radius: 0.0,
    ..look
  };
  let pixel = IOS_FILE_LI.iter().map(|(_, side)| square(*side)).sum();
  let file_li = par_map(
    &IOS_FILE_LI,
    pixel,
    |(name, side)| -> Result<(&'static str, Vec<u8>)> {
      Ok((*name, png_rgb(&logo.render(ios_look, *side, true)?)?))
    },
  )
  .into_iter()
  .collect::<Result<Vec<_>>>()?;
  for (name, data) in file_li {
    write(dir, &format!("{name}.png"), &data)?;
  }
  let entry_li = IOS_SLOT_LI
    .iter()
    .map(|(name, idiom, size, scale)| {
      format!(
        "    {{\n      \"filename\": \"{name}.png\",\n      \"idiom\": \"{idiom}\",\n      \"scale\": \"{scale}\",\n      \"size\": \"{size}\"\n    }}"
      )
    })
    .collect::<Vec<_>>()
    .join(",\n");
  write(
    dir,
    "Contents.json",
    format!(
      "{{\n  \"images\": [\n{entry_li}\n  ],\n  \"info\": {{\n    \"author\": \"web0\",\n    \"version\": 1\n  }}\n}}\n"
    )
    .as_bytes(),
  )?;
  cache.keep(Set::Ios.tag(), &key)?;
  Ok(dir.to_path_buf())
}

#[cfg(test)]
mod tests {
  use super::*;

  #[test]
  fn par_map_is_the_serial_map_in_the_order_of_the_items() {
    let item_li = (0..17u32).collect::<Vec<_>>();
    let want = item_li.iter().map(|side| square(*side)).collect::<Vec<_>>();
    // The cores, the calling thread of a set below the threshold, and a set
    // of one item, which has no second thread to fill.
    assert_eq!(par_map(&item_li, u64::MAX, |side| square(*side)), want);
    assert_eq!(par_map(&item_li, 0, |side| square(*side)), want);
    assert_eq!(
      par_map(&item_li[..1], u64::MAX, |side| square(*side)),
      vec![0]
    );
  }
}
