//! `web0.nt` of an app: the fields a manifest may leave out, the errors the
//! targets and the crop raise, and the `client.json` the client reads.

use std::fs;

use web0_cfg::{
  build_key::build_key,
  error::Error,
  manifest::{LinkMode, Manifest},
  target::{Target, TargetSet},
};

const MINIMAL_NT: &str = "\
name: demo
id: org.example.demo
version: 1.0.0
";

const FULL_NT: &str = "\
name: demo
id: org.example.demo
version: 1.2.3
ui_dir: web
start: main.html
link_mode: static
engine_preset: preset-minimal
feature_li:
  - webgl
  - svg
engine_ver: 161.0.8207.0
logo: asset/mark.svg
icon_crop:
  - 0.1
  - 0.1
  - 0.8
  - 0.8
icon_pad: 0.06
icon_bg: 1a73e8
icon_radius: 0.22
icon_trim: yes
plugin_li:
  - window
  - tray
origin_li:
  - app://localhost
plugin_scheme: web0
window:
  width: 1280
  height: 800
  frameless: yes
macos:
  category: public.app-category.productivity
  min_os: 14.0
android:
  min_sdk: 31
  target_sdk: 37
ios:
  team: TEAM123
";

fn minimal() -> Manifest {
  Manifest::parse(MINIMAL_NT).expect("a minimal manifest")
}

fn full() -> Manifest {
  Manifest::parse(FULL_NT).expect("a full manifest")
}

#[test]
fn the_fields_a_manifest_leaves_out_take_the_defaults() {
  let app = minimal();
  assert_eq!(app.ui_dir, "ui");
  assert_eq!(app.start, "index.html");
  assert_eq!(app.link_mode, LinkMode::Dylib);
  assert_eq!(app.engine_preset, "preset-standard");
  assert_eq!(app.plugin_scheme, "web0");
  assert_eq!(app.icon_crop, [0.0, 0.0, 1.0, 1.0]);
  assert!(!app.icon_trim);
  assert_eq!(app.window.width, 1024);
  assert!(!app.window.fullscreen);
  assert_eq!(app.macos.min_os, "13.0");
  assert_eq!(app.linux.category, "Utility");
  assert_eq!(app.android.min_sdk, 29);
  assert_eq!(app.android.target_sdk, 37);
  assert!(app.win.company.is_empty());
  assert!(app.feature_li.is_empty());
  assert!(app.plugin_li.is_empty());
}

#[test]
fn a_manifest_reads_every_field_it_names() {
  let app = full();
  assert_eq!(app.start, "main.html");
  assert_eq!(app.link_mode, LinkMode::Static);
  assert_eq!(app.engine_preset, "preset-minimal");
  assert_eq!(app.feature_li, ["webgl", "svg"]);
  assert_eq!(app.icon_bg, "1a73e8");
  assert!(app.icon_trim);
  assert_eq!(app.window.width, 1280);
  assert!(app.window.frameless);
  assert_eq!(app.macos.category, "public.app-category.productivity");
  assert_eq!(app.android.min_sdk, 31);
  assert_eq!(app.ios.team, "TEAM123");
}

#[test]
fn the_preset_and_the_features_are_the_set_of_the_build() {
  let app = full();
  // `preset-minimal` with `webgl` and `svg`: the key of that set on macOS.
  let key = app.build_key(Target::MacArm64).expect("a key");
  let same = build_key(
    &app.engine_ver,
    Target::MacArm64,
    ["preset-minimal", "webgl", "svg"],
  )
  .expect("a key");
  assert_eq!(key, same);
  assert!(app.check(Target::MacArm64).is_ok());
}

#[test]
fn a_manifest_that_breaks_a_rule_says_which() {
  let err = Manifest::parse("name: demo\nnope: 1\n").expect_err("an unknown field");
  assert!(format!("{err}").contains("nope"), "{err}");
  let app = full();
  // A crop with the box outside of the unit square.
  let mut bad = Manifest::parse(FULL_NT).expect("a manifest");
  bad.icon_crop = [0.5, 0.5, 0.6, 0.6];
  assert!(bad.check(Target::MacArm64).is_err());
  // A box without an area, a margin that leaves the icon no side, and a
  // corner that is not a share.
  let mut flat = Manifest::parse(FULL_NT).expect("a manifest");
  flat.icon_crop = [0.1, 0.1, 0.0, 0.8];
  assert!(matches!(
    flat.check(Target::MacArm64),
    Err(Error::Crop([0.1, 0.1, 0.0, 0.8]))
  ));
  flat.icon_crop = [0.0, 0.0, 1.0, 1.0];
  flat.icon_pad = 0.5;
  let err = flat
    .check(Target::MacArm64)
    .expect_err("a margin of half the side");
  assert_eq!(
    err.to_string(),
    "icon_pad 0.5 is not a share of the side below 0.5"
  );
  flat.icon_pad = 0.0;
  flat.icon_radius = -0.1;
  let err = flat.check(Target::MacArm64).expect_err("a negative corner");
  assert_eq!(
    err.to_string(),
    "icon_radius -0.1 is not a share of the half side below 1"
  );
  // iOS refuses the JIT.
  let mut ios = Manifest::parse(FULL_NT).expect("a manifest");
  ios.feature_li.push("jit".into());
  let err = ios.check(Target::IosArm64).expect_err("ios no jit");
  assert_eq!(err.to_string(), "ios-arm64 refuses \"jit\"");
  assert!(app.check(Target::LinuxX64).is_ok());
  // A link mode outside of the three the table names.
  let err = Manifest::parse("name: demo\nid: org.example.demo\nversion: 1\nlink_mode: zip\n")
    .expect_err("a link mode");
  assert!(format!("{err}").contains("dylib"), "{err}");
}

#[test]
fn the_third_link_mode_is_rebuild() {
  let app = Manifest::parse("name: demo\nid: org.example.demo\nversion: 1\nlink_mode: rebuild\n")
    .expect("a manifest");
  assert_eq!(app.link_mode, LinkMode::Rebuild);
}

#[test]
fn the_client_json_carries_what_the_client_reads() {
  let text = full().client_json().expect("json");
  let json: sonic_rs::Value = sonic_rs::from_str(&text).expect("json reads back");
  assert_eq!(json["name"], "demo");
  assert_eq!(json["app"], "web");
  assert_eq!(json["start"], "main.html");
  assert_eq!(json["plugin_scheme"], "web0");
  assert_eq!(json["plugin_li"][1], "tray");
  assert_eq!(json["origin_li"][0], "app://localhost");
  assert_eq!(json["window"]["width"], 1280);
  // What the build needs is not what the client needs.
  let text = text.as_str();
  assert!(!text.contains("engine_ver"));
  assert!(!text.contains("icon_crop"));
  assert!(!text.contains("min_sdk"));
}

#[test]
fn the_reference_app_passes_the_checker_on_every_target() {
  // `app/sysinfo` writes the necessary only: what it leaves out is a default.
  let path = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../app/sysinfo/web0.nt");
  let text = fs::read_to_string(path).expect("the manifest of the demo");
  let app = Manifest::parse(&text).expect("it parses");
  assert_eq!(app.plugin_li, ["sysinfo"]);
  assert_eq!((app.window.width, app.window.height), (1280, 800));
  assert_eq!(app.logo, "asset/logo.svg");
  for target in TargetSet::ALL.iter() {
    app
      .check(target)
      .unwrap_or_else(|err| panic!("{target}: {err}"));
  }
}
