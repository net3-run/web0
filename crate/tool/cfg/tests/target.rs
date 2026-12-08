//! A name of the command line to a set of targets: the groups, the systems,
//! the aliases and the triples.

use web0_cfg::{
  error::Error,
  target::{Os, Target, TargetSet, resolve},
};

#[test]
fn a_group_resolves_to_its_targets() {
  let desktop = resolve("desktop").expect("desktop");
  assert_eq!(desktop.len(), 6);
  assert!(desktop.has(Target::MacArm64) && desktop.has(Target::LinuxArm64));
  assert!(!desktop.has(Target::IosSim));
  assert_eq!(resolve("mobile").expect("mobile").len(), 4);
  assert_eq!(resolve("all").expect("all").len(), 10);
  assert_eq!(resolve("host").expect("host").len(), 1);
}

#[test]
fn a_system_a_target_and_a_triple_resolve_apart() {
  assert_eq!(
    resolve("mac").expect("a system"),
    TargetSet::of(&[Target::MacArm64, Target::MacX64])
  );
  assert_eq!(
    resolve("mac-arm64").expect("an alias"),
    TargetSet::of(&[Target::MacArm64])
  );
  assert_eq!(
    resolve("x86_64-pc-windows-msvc").expect("a triple"),
    TargetSet::of(&[Target::WinX64])
  );
  assert!(matches!(resolve("macos"), Err(Error::Target(name)) if name.as_ref() == "macos"));
  assert_eq!(Target::WinArm64.os(), Os::Win);
}

#[test]
fn the_targets_of_a_set_come_in_the_order_of_the_table() {
  let got: Vec<Target> = resolve("mobile").expect("mobile").iter().collect();
  assert_eq!(
    got,
    [
      Target::AndroidArm64,
      Target::AndroidX64,
      Target::IosArm64,
      Target::IosSim
    ]
  );
  // A set keeps the order of the enumeration, not the order of the call.
  let got: Vec<Target> = TargetSet::of(&[Target::WinX64, Target::MacArm64])
    .iter()
    .collect();
  assert_eq!(got, [Target::MacArm64, Target::WinX64]);
  assert_eq!(TargetSet::default().iter().count(), 0);
}
