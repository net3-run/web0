//! The build key against the vectors `script/build_key_vector.json` pins:
//! the same set of features hashes the same in Rust and in the scripts.

use serde::Deserialize;
use web0_cfg::{
  build_key::{build_key, close, name_li},
  target::Target,
};

#[derive(Deserialize)]
struct Vector {
  chromium_ver: String,
  target_triple: String,
  feature_li: Vec<String>,
  build_key: String,
}

/// The vector file of the repository, read at compile time. The path is
/// rooted at the crate so that moving the source files keeps it right.
const VECTOR_LI: &str = include_str!(concat!(
  env!("CARGO_MANIFEST_DIR"),
  "/../../../script/build_key_vector.json"
));

fn vector_li() -> Vec<Vector> {
  sonic_rs::from_str(VECTOR_LI).expect("the vector file is JSON of its own shape")
}

#[test]
fn every_pinned_vector_gives_its_key() {
  let vector_li = vector_li();
  assert!(vector_li.len() >= 7, "the vectors shrank");
  for vector in &vector_li {
    let target = Target::by_name(&vector.target_triple)
      .unwrap_or_else(|| panic!("the triple of a vector: {}", vector.target_triple));
    let key = build_key(
      &vector.chromium_ver,
      target,
      vector.feature_li.iter().map(String::as_str),
    )
    .unwrap_or_else(|err| panic!("{}: {err}", vector.target_triple));
    assert_eq!(
      key,
      vector.build_key,
      "{} with {}",
      vector.target_triple,
      vector.feature_li.join(",")
    );
  }
}

#[test]
fn a_preset_and_the_host_flag_stay_out_of_the_key() {
  // The third vector: only `jit` reaches the digest.
  let a = build_key(
    "161.0.8207.0",
    Target::LinuxX64,
    ["preset-standard", "macos-private-api", "jit"],
  );
  let b = build_key("161.0.8207.0", Target::LinuxX64, ["jit"]);
  assert_eq!(a.expect("a key"), b.expect("a key"));
  // No feature at all is the digest of an empty text.
  let empty = build_key("161.0.8207.0", Target::WinX64, []).expect("a key");
  assert!(empty.ends_with("-e3b0c44298fc"), "{empty}");
}

#[test]
fn the_target_reaches_the_key_by_alias_and_by_triple() {
  assert_eq!(Target::by_name("mac-arm64"), Some(Target::MacArm64));
  assert_eq!(
    Target::by_name("aarch64-apple-darwin"),
    Some(Target::MacArm64)
  );
  assert_eq!(Target::by_name("mac"), None);
  let by_alias = build_key("v", Target::IosSim, ["webgl"]).expect("a key");
  let by_triple = build_key(
    "v",
    Target::by_name("aarch64-apple-ios-sim").expect("the simulator"),
    ["webgl"],
  )
  .expect("a key");
  assert_eq!(by_alias, by_triple);
}

#[test]
fn an_unknown_feature_and_the_jit_of_ios_are_refused() {
  let err = build_key("v", Target::MacArm64, ["no-such-feature"]).expect_err("unknown");
  assert!(err.to_string().contains("no-such-feature"), "{err}");
  let err = build_key("v", Target::IosArm64, ["preset-minimal", "jit"]).expect_err("ios no jit");
  assert_eq!(err.to_string(), "ios-arm64 refuses \"jit\"");
  // The baseline tier pulls the JIT in, so it is refused the same way.
  assert!(build_key("v", Target::IosArm64, ["jit-baseline"]).is_err());
  // The simulator is iOS too.
  assert!(build_key("v", Target::IosSim, ["jit"]).is_err());
}

#[test]
fn a_closed_set_names_every_feature_it_reaches() {
  // `jit-baseline` implies `jit`; the names come in the order of the table.
  let got: Vec<&str> = name_li(close(["jit-baseline"]).expect("a closed set")).collect();
  assert_eq!(got, ["jit", "jit-baseline"]);
  // A mask with a bit outside of the table names nothing of it.
  assert_eq!(name_li(1 << 100).count(), 0);
}
