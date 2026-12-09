//! A policy out of rules, and what it says of a few pages.
//!
//! Run with `cargo run -p web0_policy --example rule`.

use web0_policy::{Ask, Policy, Rule, Site, perm_li};

fn main() {
  // Whose page, and what it may do there. A rule only allows: what no rule
  // allows is denied.
  let rule_li = [
    // The pages of the application itself: everything.
    Rule {
      origin: "app://*",
      allow_li: &["*"],
    },
    // A site with its subdomains: the camera, and one module to import.
    Rule {
      origin: "https://*.example.com",
      allow_li: &["camera", "plugin:sysinfo"],
    },
    // A page of the development server, on any port.
    Rule {
      origin: "http://localhost:*",
      allow_li: &["geolocation"],
    },
  ];
  let policy = Policy::new(&rule_li).expect("the rules are written right");

  // A request: where the page is from, and what it asks for.
  let site = Site {
    scheme: "https",
    host: "app.example.com",
    port: None,
    opaque: false,
    fenced: false,
  };
  assert!(policy.allows(site, Ask::Perm("camera")));
  assert!(policy.allows(site, Ask::Module("sysinfo")));
  assert!(!policy.allows(site, Ask::Perm("geolocation")));
  // The domain itself is not one of its subdomains.
  let apex = Site {
    host: "example.com",
    ..site
  };
  assert!(!policy.allows(apex, Ask::Perm("camera")));

  // Every permission a rule can name.
  for name in perm_li() {
    println!("{name}");
  }
}
