use std::{iter, result::Result as StdResult};

use serde::{Deserialize, Deserializer, Serialize, de};
use strum::EnumString;

use crate::{
  build_key,
  error::{Error, Result},
  target::Target,
};

/// The scheme the pages import the plugins by.
const SCHEME: &str = "web0";

/// How a build gets the engine and the plugins.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, EnumString)]
#[strum(serialize_all = "kebab-case")]
pub enum LinkMode {
  /// The engine is a dynamic library, so are the plugins: it loads them
  /// at run time.
  #[default]
  Dylib,
  /// The engine is a static library, the plugins link into the executable.
  Static,
  /// The engine is rebuilt from the source tree with the features on.
  Rebuild,
}

impl<'de> Deserialize<'de> for LinkMode {
  fn deserialize<D: Deserializer<'de>>(de: D) -> StdResult<Self, D::Error> {
    let text = <&str>::deserialize(de)?;
    Self::try_from(text)
      .map_err(|_| de::Error::unknown_variant(text, &["dylib", "static", "rebuild"]))
  }
}

/// The size and the look of the first window.
#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
#[serde(default, deny_unknown_fields)]
pub struct Window {
  pub width: u32,
  pub height: u32,
  pub fullscreen: bool,
  /// No title bar and no border, the page draws what it wants.
  pub frameless: bool,
}

impl Default for Window {
  fn default() -> Self {
    Self {
      width: 1024,
      height: 768,
      fullscreen: false,
      frameless: false,
    }
  }
}

/// macOS: the bundle and its signature.
#[derive(Debug, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Macos {
  /// `LSApplicationCategoryType`, empty for none.
  pub category: String,
  /// `LSMinimumSystemVersion`, what the engine needs by default.
  pub min_os: String,
  /// The entitlements added to the ones the pack writes on its own.
  pub entitlement_li: Vec<String>,
  /// The identity of the signature, empty for an ad hoc one.
  pub sign_id: String,
}

impl Default for Macos {
  fn default() -> Self {
    Self {
      category: String::new(),
      min_os: "13.0".into(),
      entitlement_li: Vec::new(),
      sign_id: String::new(),
    }
  }
}

/// Windows: the version resource of the executable.
#[derive(Debug, Default, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Win {
  pub company: String,
  /// Empty for the name of the app.
  pub description: String,
  pub copyright: String,
}

/// Linux: the entry of the desktop menu.
#[derive(Debug, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Linux {
  /// The main category of the desktop entry.
  pub category: String,
  pub keyword_li: Vec<String>,
}

impl Default for Linux {
  fn default() -> Self {
    Self {
      category: "Utility".into(),
      keyword_li: Vec::new(),
    }
  }
}

/// Android: the SDK levels and the key of the signature.
#[derive(Debug, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Android {
  pub min_sdk: u32,
  pub target_sdk: u32,
  /// The keystore of the signature, empty for the debug key.
  pub keystore: String,
  pub key_alias: String,
}

impl Default for Android {
  fn default() -> Self {
    Self {
      min_sdk: 29,
      target_sdk: 37,
      keystore: String::new(),
      key_alias: String::new(),
    }
  }
}

/// iOS: the team and the profile of the signature.
#[derive(Debug, Default, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Ios {
  pub team: String,
  pub provisioning: String,
}

/// The app as the client reads it at run time: `client.json`, beside the
/// executable. Every text borrows from the manifest, nothing is copied.
#[derive(Debug, Serialize)]
pub struct Client<'a> {
  pub name: &'a str,
  /// Where the pages are, the site of `app://`.
  pub app: &'a str,
  /// A page in `app`, or a URL.
  pub start: &'a str,
  pub plugin_li: &'a [String],
  pub plugin_scheme: &'a str,
  pub origin_li: &'a [String],
  pub window: Window,
}

/// The manifest of an app, `web0.nt`.
#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Manifest {
  pub name: String,
  /// A reverse domain name: the bundle id on Apple systems, the
  /// application id on Android.
  pub id: String,
  pub version: String,
  #[serde(default = "ui_dir")]
  pub ui_dir: String,
  #[serde(default = "start")]
  pub start: String,
  #[serde(default)]
  pub link_mode: LinkMode,
  #[serde(default = "preset")]
  pub engine_preset: String,
  /// The features on, beside the ones the preset brings.
  #[serde(default)]
  pub feature_li: Vec<String>,
  /// Empty for the version of the engine package.
  #[serde(default)]
  pub engine_ver: String,
  /// Empty for the source of the releases.
  #[serde(default)]
  pub mirror_url: String,
  /// The SVG every icon comes out of.
  #[serde(default = "logo")]
  pub logo: String,
  /// What of the logo the icon shows: x, y, width and height, each a share
  /// of the logo.
  #[serde(default = "crop")]
  pub icon_crop: [f32; 4],
  /// The empty margin around the icon, a share of its side.
  #[serde(default)]
  pub icon_pad: f32,
  /// The color under the icon, `RRGGBB`, empty for transparent.
  #[serde(default)]
  pub icon_bg: String,
  /// The roundness of the corners, a share of the half side.
  #[serde(default)]
  pub icon_radius: f32,
  /// Whether the icon shows the box the logo draws in, not its whole canvas.
  /// `icon_crop` is then left alone.
  #[serde(default)]
  pub icon_trim: bool,
  #[serde(default)]
  pub splash: String,
  #[serde(default)]
  pub tray_icon: String,
  #[serde(default)]
  pub dmg_bg: String,
  #[serde(default)]
  pub win_banner: String,
  #[serde(default)]
  pub plugin_li: Vec<String>,
  #[serde(default = "scheme")]
  pub plugin_scheme: String,
  /// The origins allowed to import the plugins.
  #[serde(default)]
  pub origin_li: Vec<String>,
  #[serde(default)]
  pub window: Window,
  #[serde(default)]
  pub macos: Macos,
  #[serde(default)]
  pub win: Win,
  #[serde(default)]
  pub linux: Linux,
  #[serde(default)]
  pub android: Android,
  #[serde(default)]
  pub ios: Ios,
}

/// The largest margin that leaves the icon a side: at half the side the
/// margins meet in the middle.
const PAD_MAX: f32 = 0.5;

impl Manifest {
  /// Reads `web0.nt`.
  pub fn parse(text: &str) -> Result<Self> {
    Ok(serde_nt::from_str(text)?)
  }

  /// The preset with the features on.
  pub fn feature_li(&self) -> impl Iterator<Item = &str> {
    iter::once(self.engine_preset.as_str()).chain(self.feature_li.iter().map(String::as_str))
  }

  /// What the table knows and the target refuses, and whether the crop is a
  /// box of the unit square with an area, the margin a share that leaves the
  /// icon a side and the corner a share of the half side.
  pub fn check(&self, target: Target) -> Result<()> {
    build_key::check(target, self.feature_li())?;
    let [x, y, w, h] = self.icon_crop;
    if [x, y, w, h].iter().any(|v| !(0.0..=1.0).contains(v))
      || w <= 0.0
      || h <= 0.0
      || x + w > 1.0
      || y + h > 1.0
    {
      return Err(Error::Crop(self.icon_crop));
    }
    if !(0.0..PAD_MAX).contains(&self.icon_pad) {
      return Err(Error::Pad(self.icon_pad));
    }
    if !(0.0..=1.0).contains(&self.icon_radius) {
      return Err(Error::Radius(self.icon_radius));
    }
    Ok(())
  }

  /// The key of the engine build the app needs on a target.
  pub fn build_key(&self, target: Target) -> Result<String> {
    build_key::build_key(&self.engine_ver, target, self.feature_li())
  }

  /// What the client reads at run time.
  pub fn client(&self) -> Client<'_> {
    Client {
      name: &self.name,
      app: &self.ui_dir,
      start: &self.start,
      plugin_li: &self.plugin_li,
      plugin_scheme: &self.plugin_scheme,
      origin_li: &self.origin_li,
      window: self.window,
    }
  }

  /// `client.json` of the app.
  pub fn client_json(&self) -> Result<String> {
    Ok(sonic_rs::to_string_pretty(&self.client())?)
  }
}

fn ui_dir() -> String {
  "ui".into()
}

fn start() -> String {
  "index.html".into()
}

fn preset() -> String {
  "preset-standard".into()
}

fn logo() -> String {
  "logo.svg".into()
}

fn crop() -> [f32; 4] {
  [0.0, 0.0, 1.0, 1.0]
}

fn scheme() -> String {
  SCHEME.into()
}
