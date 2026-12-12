//! The policy engine of web0: one table says which page may use a permission
//! or import a module.
//!
//! A rule is an origin pattern and the names it allows. A request is allowed
//! where the origin of the page it comes from matches a rule that has the
//! name. Nothing else is allowed, nothing is asked of the user, and nothing
//! is kept from one request to the next.
//!
//! ```
//! use web0_core::{Ask, Origin, Policy, Rule};
//!
//! let rule_li = [Rule {
//!   origin: "https://*.example.com",
//!   allow_li: &["camera", "plugin:sysinfo"],
//! }];
//! let policy = Policy::new(&rule_li)?;
//! let origin = Origin {
//!   scheme: "https",
//!   host: "app.example.com",
//!   port: None,
//!   opaque: false,
//!   fenced: false,
//! };
//! assert!(policy.allows(origin, Ask::Module("sysinfo")));
//! assert!(!policy.allows(origin, Ask::Perm("geolocation")));
//! # Ok::<(), web0_core::PolicyError>(())
//! ```

use crate::{
  error::{PolicyError, Why},
  origin::{Origin, Pattern},
};

/// A permission of a page, as the config names it: the name of the
/// Permissions API where there is one, else the value of the engine's
/// `PermissionType` in the lower case with hyphens. One for each value of
/// that enum. Sorted, for a search by half.
const PERM_LI: &[&str] = &[
  "ar",
  "automatic-fullscreen",
  "background-fetch",
  "background-sync",
  "camera",
  "camera-pan-tilt-zoom",
  "captured-surface-control",
  "clipboard-read",
  "clipboard-write",
  "display-capture",
  "geolocation",
  "geolocation-approximate",
  "hand-tracking",
  "idle-detection",
  "keyboard-lock",
  "local-fonts",
  "local-network",
  "local-network-access",
  "loopback-network",
  "microphone",
  "midi",
  "midi-sysex",
  "nfc",
  "notifications",
  "payment-handler",
  "periodic-background-sync",
  "persistent-storage",
  "pointer-lock",
  "protected-media-identifier",
  "public-key-credentials-remote-client-data-json",
  "screen-wake-lock",
  "sensors",
  "smart-card",
  "speaker-selection",
  "storage-access",
  "system-wake-lock",
  "vr",
  "web-app-installation",
  "web-printing",
  "window-management",
];

/// What names every permission and every module.
const ANY: &str = "*";
/// What tells a module from a permission in a name.
const MODULE: &str = "plugin:";

/// A rule as the client hands it over, before the engine compiles it. The
/// startup script makes them with `allow` of `web0:app` (1602).
#[derive(Debug)]
pub struct Rule<'a> {
  /// The origin pattern: whose page the rule is about.
  pub origin: &'a str,
  /// What the page may do: permissions, `plugin:<module>`, or `*`.
  pub allow_li: &'a [&'a str],
}

/// What a page asks for.
#[derive(Clone, Copy, Debug)]
pub enum Ask<'a> {
  /// A permission, by its name in the config.
  Perm(&'a str),
  /// To import the binary module `name`.
  Module(&'a str),
}

impl<'a> Ask<'a> {
  /// What a name of a rule asks for. `plugin:` tells a module. The rest
  /// is a permission, whether the vocabulary has it or not: one it does not
  /// have is allowed by `*` alone.
  pub fn new(name: &'a str) -> Self {
    match name.strip_prefix(MODULE) {
      Some(module) => Self::Module(module),
      None => Self::Perm(name),
    }
  }
}

/// The policy: the rules the client handed over, compiled once.
#[derive(Debug)]
pub struct Policy {
  rule_li: Vec<Compiled>,
}

impl Policy {
  /// Compiles the rules. The first rule that is wrong is the error.
  pub fn new(rule_li: &[Rule<'_>]) -> Result<Self, PolicyError> {
    // One pass over the rules, stopped by the first one that is wrong.
    let rule_li = rule_li
      .iter()
      .enumerate()
      .map(|(at, rule)| Compiled::new(rule).map_err(|why| PolicyError { rule: at + 1, why }))
      .collect::<Result<_, _>>()?;
    Ok(Self { rule_li })
  }

  /// Whether a rule is about the page at `origin`: a page of that origin may
  /// enter an application window. The names of the rule say what the page
  /// may do there; a rule with no name is a page with a window and nothing
  /// more.
  pub fn trusted(&self, origin: Origin<'_>) -> bool {
    self.rule_li.iter().any(|rule| rule.origin.matches(origin))
  }

  /// Whether the page at `origin` gets what it asks for: some rule is about
  /// that origin and has the name. Walks the rules once, and stops at the
  /// first yes. A name that is nothing is allowed by nobody, `*` included.
  pub fn allows(&self, origin: Origin<'_>, ask: Ask<'_>) -> bool {
    match ask {
      // A permission is one bit of the mask of its rule. `*` fills every bit,
      // so a name the vocabulary does not have is allowed by `*` alone.
      Ask::Perm(name) if !name.is_empty() => match PERM_LI.binary_search(&name) {
        Ok(at) => {
          let bit = 1u64 << at;
          self
            .rule_li
            .iter()
            .any(|rule| rule.origin.matches(origin) && rule.perm_mask & bit != 0)
        }
        Err(_) => self
          .rule_li
          .iter()
          .any(|rule| rule.origin.matches(origin) && rule.perm_mask == u64::MAX),
      },
      // A module is the whole set of modules, or one of the names the rule
      // writes. The set is a handful of names at most.
      Ask::Module(name) if !name.is_empty() => self.rule_li.iter().any(|rule| {
        rule.origin.matches(origin)
          && (rule.module_all || rule.module_li.iter().any(|one| one.as_ref() == name))
      }),
      _ => false,
    }
  }
}

/// A rule as the engine keeps it. The permissions the rule allows are a bit
/// per name of the vocabulary; the modules are the whole set or the names it
/// writes, which no mask can hold.
#[derive(Debug)]
struct Compiled {
  origin: Pattern,
  perm_mask: u64,
  module_all: bool,
  module_li: Vec<Box<str>>,
}

impl Compiled {
  fn new(rule: &Rule<'_>) -> Result<Self, Why> {
    let origin = Pattern::new(rule.origin)?;
    let mut perm_mask = 0u64;
    let mut module_all = false;
    let mut module_li = Vec::new();
    // One pass over the names: a `*` fills both sides of the rule, and every
    // other name is checked as it lands in the mask or the list.
    for &name in rule.allow_li {
      if name == ANY {
        perm_mask = u64::MAX;
        module_all = true;
      } else if let Some(module) = name.strip_prefix(MODULE) {
        if module == ANY {
          module_all = true;
        } else if is_module(module) {
          module_li.push(module.into());
        } else {
          return Err(Why::Name(name.to_owned()));
        }
      } else {
        let at = PERM_LI
          .binary_search(&name)
          .map_err(|_| Why::Name(name.to_owned()))?;
        perm_mask |= 1u64 << at;
      }
    }
    Ok(Self {
      origin,
      perm_mask,
      module_all,
      module_li,
    })
  }
}

/// Whether `name` is the name of a module: the lower case, the digits and
/// the underscore, opening on a letter or an underscore.
fn is_module(name: &str) -> bool {
  let mut byte_li = name.bytes();
  byte_li
    .next()
    .is_some_and(|b| b.is_ascii_lowercase() || b == b'_')
    && byte_li.all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')
}

// The table is what `Compiled::new` searches by half: the order and the names
// are an invariant no caller can see.
#[cfg(test)]
mod tests {
  use super::{PERM_LI, Policy, Rule};

  #[test]
  fn the_vocabulary_is_sorted_and_takes_every_name() {
    assert!(PERM_LI.is_sorted() && PERM_LI.windows(2).all(|pair| pair[0] != pair[1]));
    for &name in PERM_LI {
      assert!(
        Policy::new(&[Rule {
          origin: "*",
          allow_li: &[name],
        }])
        .is_ok(),
        "{name}"
      );
    }
  }
}
