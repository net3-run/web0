use std::env::consts::{ARCH, OS};

use strum::{Display, EnumCount, EnumIter, EnumString, FromRepr, IntoEnumIterator};

use crate::error::{Error, Result};

/// The five systems. The name of each is what `web0.nt` and the command
/// line call it.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, Display, EnumString)]
#[strum(serialize_all = "kebab-case")]
pub enum Os {
  Mac,
  Win,
  Linux,
  Android,
  Ios,
}

/// The ten build targets: arm64 and x64 on five systems. The name of a
/// variant is its alias, `mac-arm64` and the like.
#[derive(
  Clone, Copy, Debug, PartialEq, Eq, Hash, Display, EnumCount, EnumIter, EnumString, FromRepr,
)]
#[strum(serialize_all = "kebab-case")]
pub enum Target {
  MacArm64,
  MacX64,
  WinX64,
  WinArm64,
  LinuxX64,
  LinuxArm64,
  AndroidArm64,
  AndroidX64,
  IosArm64,
  IosSim,
}

/// A choice of targets, a bit each in the order of `Target`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TargetSet(u16);

/// Every target has a bit in `TargetSet`: the generator of `ALL` and the
/// shift of a bit rely on it.
const _: () = assert!(Target::COUNT <= u16::BITS as usize);

impl Target {
  /// The Rust triple, what `--target` of a build takes.
  pub const fn triple(self) -> &'static str {
    match self {
      Self::MacArm64 => "aarch64-apple-darwin",
      Self::MacX64 => "x86_64-apple-darwin",
      Self::WinX64 => "x86_64-pc-windows-msvc",
      Self::WinArm64 => "aarch64-pc-windows-msvc",
      Self::LinuxX64 => "x86_64-unknown-linux-gnu",
      Self::LinuxArm64 => "aarch64-unknown-linux-gnu",
      Self::AndroidArm64 => "aarch64-linux-android",
      Self::AndroidX64 => "x86_64-linux-android",
      Self::IosArm64 => "aarch64-apple-ios",
      Self::IosSim => "aarch64-apple-ios-sim",
    }
  }

  /// The system of the target.
  pub const fn os(self) -> Os {
    match self {
      Self::MacArm64 | Self::MacX64 => Os::Mac,
      Self::WinX64 | Self::WinArm64 => Os::Win,
      Self::LinuxX64 | Self::LinuxArm64 => Os::Linux,
      Self::AndroidArm64 | Self::AndroidX64 => Os::Android,
      Self::IosArm64 | Self::IosSim => Os::Ios,
    }
  }

  /// The target by alias, `mac-arm64`, or by triple, `aarch64-apple-darwin`.
  pub fn by_name(name: &str) -> Option<Self> {
    Self::try_from(name)
      .ok()
      .or_else(|| Self::iter().find(|target| target.triple() == name))
  }

  /// The target of the machine this code was built for: a binary running
  /// under Rosetta reports x64, one built for a simulator reports the
  /// simulator. `None` on a machine the ten targets do not cover.
  pub fn host() -> Option<Self> {
    let target = match (OS, ARCH) {
      ("macos", "aarch64") => Self::MacArm64,
      ("macos", "x86_64") => Self::MacX64,
      ("windows", "x86_64") => Self::WinX64,
      ("windows", "aarch64") => Self::WinArm64,
      ("linux", "x86_64") => Self::LinuxX64,
      ("linux", "aarch64") => Self::LinuxArm64,
      ("android", "aarch64") => Self::AndroidArm64,
      ("android", "x86_64") => Self::AndroidX64,
      // The simulator is told by the environment of the triple: rustc
      // prints `target_env="sim"` for `aarch64-apple-ios-sim`, nothing for
      // `aarch64-apple-ios`.
      ("ios", "aarch64") if !cfg!(target_env = "sim") => Self::IosArm64,
      ("ios", "aarch64") => Self::IosSim,
      _ => return None,
    };
    Some(target)
  }
}

impl TargetSet {
  /// Every target.
  pub const ALL: Self = Self((1 << Target::COUNT) - 1);
  /// What has a screen, a keyboard and a mouse.
  pub const DESKTOP: Self = Self::of(&[
    Target::MacArm64,
    Target::MacX64,
    Target::WinX64,
    Target::WinArm64,
    Target::LinuxX64,
    Target::LinuxArm64,
  ]);
  /// What is carried.
  pub const MOBILE: Self = Self::of(&[
    Target::AndroidArm64,
    Target::AndroidX64,
    Target::IosArm64,
    Target::IosSim,
  ]);

  /// A list of targets.
  pub const fn of(target_li: &[Target]) -> Self {
    let mut set = Self(0);
    let mut idx = 0;
    while idx < target_li.len() {
      set = set.plus(target_li[idx]);
      idx += 1;
    }
    set
  }

  /// The targets of a system.
  pub const fn of_os(os: Os) -> Self {
    match os {
      Os::Mac => Self::of(&[Target::MacArm64, Target::MacX64]),
      Os::Win => Self::of(&[Target::WinX64, Target::WinArm64]),
      Os::Linux => Self::of(&[Target::LinuxX64, Target::LinuxArm64]),
      Os::Android => Self::of(&[Target::AndroidArm64, Target::AndroidX64]),
      Os::Ios => Self::of(&[Target::IosArm64, Target::IosSim]),
    }
  }

  pub const fn has(self, target: Target) -> bool {
    self.0 & (1 << target as u16) != 0
  }

  /// This set and one more target.
  pub const fn plus(self, target: Target) -> Self {
    Self(self.0 | 1 << target as u16)
  }

  /// The number of targets.
  pub const fn len(self) -> usize {
    self.0.count_ones() as usize
  }

  /// Whether no target is chosen.
  pub const fn is_empty(self) -> bool {
    self.0 == 0
  }

  /// The targets, in the order of `Target`.
  pub fn iter(self) -> impl Iterator<Item = Target> {
    let set = self;
    (0..Target::COUNT as u16)
      .filter_map(|bit| Target::from_repr(bit as usize))
      .filter(move |target| set.has(*target))
  }
}

/// What a name picks: `all`, `host`, the group `desktop` or `mobile`, a
/// system, a target by alias or by triple.
pub fn resolve(name: &str) -> Result<TargetSet> {
  let set = match name {
    "all" => TargetSet::ALL,
    "host" => TargetSet::of(&[Target::host().ok_or_else(|| Error::Target(name.into()))?]),
    "desktop" => TargetSet::DESKTOP,
    "mobile" => TargetSet::MOBILE,
    _ => match Os::try_from(name) {
      // A system first: no alias of a target is a system name.
      Ok(os) => TargetSet::of_os(os),
      Err(_) => {
        let target = Target::by_name(name).ok_or_else(|| Error::Target(name.into()))?;
        TargetSet::of(&[target])
      }
    },
  };
  Ok(set)
}
