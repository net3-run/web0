//! The policy engine of web0: one table says which page may use a permission
//! or import a module.
//!
//! A rule is an origin pattern and the names it allows. A request is allowed
//! where the origin of the page it comes from matches a rule that has the
//! name. Nothing else is allowed, nothing is asked of the user, and nothing
//! is kept from one request to the next.
//!
//! ```
//! use web0_policy::{Ask, Policy, Rule, Site};
//!
//! let rule_li = [Rule {
//!   origin: "https://*.example.com",
//!   allow_li: &["camera", "plugin:sysinfo"],
//! }];
//! let policy = Policy::new(&rule_li)?;
//! let site = Site {
//!   scheme: "https",
//!   host: "app.example.com",
//!   port: None,
//!   opaque: false,
//!   fenced: false,
//! };
//! assert!(policy.allows(site, Ask::Module("sysinfo")));
//! assert!(!policy.allows(site, Ask::Perm("geolocation")));
//! # Ok::<(), web0_policy::Error>(())
//! ```

#![deny(unsafe_code)]

mod error;
mod ffi;
mod origin;

pub use error::{Error, Why};
use origin::Pattern;
pub use origin::Site;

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
  pub fn new(rule_li: &[Rule<'_>]) -> Result<Self, Error> {
    // One pass over the rules, stopped by the first one that is wrong.
    let rule_li = rule_li
      .iter()
      .enumerate()
      .map(|(at, rule)| Compiled::new(rule).map_err(|why| Error { rule: at + 1, why }))
      .collect::<Result<_, _>>()?;
    Ok(Self { rule_li })
  }

  /// Whether a rule is about the page at `site`: a page of that origin may
  /// enter an application window. The names of the rule say what the page
  /// may do there; a rule with no name is a page with a window and nothing
  /// more.
  pub fn trusted(&self, site: Site<'_>) -> bool {
    self.rule_li.iter().any(|rule| rule.origin.matches(site))
  }

  /// Whether the page at `site` gets what it asks for: some rule is about
  /// that origin and has the name. Walks the rules once, and stops at the
  /// first yes. A name that is nothing is allowed by nobody, `*` included.
  pub fn allows(&self, site: Site<'_>, ask: Ask<'_>) -> bool {
    let named = match ask {
      Ask::Perm(name) | Ask::Module(name) => !name.is_empty(),
    };
    named
      && self.rule_li.iter().any(|rule| {
        rule.origin.matches(site) && rule.allow_li.iter().any(|allow| allow.covers(ask))
      })
  }
}

/// A rule as the engine keeps it.
#[derive(Debug)]
struct Compiled {
  origin: Pattern,
  allow_li: Vec<Allow>,
}

impl Compiled {
  fn new(rule: &Rule<'_>) -> Result<Self, Why> {
    Ok(Self {
      origin: Pattern::new(rule.origin)?,
      allow_li: rule
        .allow_li
        .iter()
        .map(|name| Allow::new(name))
        .collect::<Result<_, _>>()?,
    })
  }
}

/// What a rule lets a page do.
#[derive(Debug)]
enum Allow {
  /// Every permission and every module.
  All,
  /// One permission of the vocabulary.
  Perm(&'static str),
  /// One module by name, or every loaded module where there is none.
  Module(Option<Box<str>>),
}

impl Allow {
  /// What a name of a rule allows. A name that is neither in the
  /// vocabulary nor a module is the error.
  fn new(name: &str) -> Result<Self, Why> {
    if name == ANY {
      return Ok(Self::All);
    }
    if let Some(module) = name.strip_prefix(MODULE) {
      let known = match module {
        ANY => Self::Module(None),
        name if is_module(name) => Self::Module(Some(name.into())),
        _ => return Err(Why::Name(name.to_owned())),
      };
      return Ok(known);
    }
    PERM_LI
      .binary_search(&name)
      .map(|at| Self::Perm(PERM_LI[at]))
      .map_err(|_| Why::Name(name.to_owned()))
  }

  /// Whether this covers what the page asks for.
  fn covers(&self, ask: Ask<'_>) -> bool {
    match (self, ask) {
      (Self::All, _) => true,
      (Self::Perm(one), Ask::Perm(ask)) => *one == ask,
      (Self::Module(None), Ask::Module(_)) => true,
      (Self::Module(Some(one)), Ask::Module(ask)) => one.as_ref() == ask,
      _ => false,
    }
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

// The table is what `Allow::new` searches by half: the order and the names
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
