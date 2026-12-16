//! The engine against the rules of a config and the requests of pages.
//!
//! An origin here is what the engine of URLs gives: the lower case, IPv6 in
//! brackets, and the default port of the scheme where the page left the port
//! out.

use std::{
  ffi::{CStr, CString, c_char, c_void},
  iter::once,
  ptr::{null, null_mut},
};

use web0_core::{Ask, Origin, Policy, PolicyError, Rule, Why};

/// A page by the parts of its origin.
fn site<'a>(scheme: &'a str, host: &'a str, port: Option<u16>) -> Origin<'a> {
  Origin {
    scheme,
    host,
    port,
    opaque: false,
    fenced: false,
  }
}

/// A policy out of pairs of an origin pattern and what it allows.
fn policy(rule_li: &[(&str, &[&str])]) -> Policy {
  let rule_li = rule_li
    .iter()
    .map(|(origin, allow_li)| Rule { origin, allow_li })
    .collect::<Vec<_>>();
  Policy::new(&rule_li).expect("the rules of a test are written right")
}

/// Whether `origin` lets `site` have `ask` where it allows `allow_li`.
fn allows(origin: &str, allow_li: &[&str], site: Origin<'_>, ask: Ask<'_>) -> bool {
  policy(&[(origin, allow_li)]).allows(site, ask)
}

/// The error of a rule of one pattern and one name, or the lack of one.
fn error_of(origin: &str, allow_li: &[&str]) -> PolicyError {
  Policy::new(&[Rule { origin, allow_li }]).expect_err("the rule of a test is written wrong")
}

#[test]
fn a_wildcard_alone_is_every_origin() {
  let site = site("app", "sysinfo", Some(7));
  assert!(allows("*", &["camera"], site, Ask::Perm("camera")));
  assert!(!allows("*", &["camera"], site, Ask::Perm("geolocation")));
}

#[test]
fn an_exact_pattern_wants_the_same_origin() {
  let (origin, allow_li, ask) = (
    "https://Example.COM",
    &["geolocation"][..],
    Ask::Perm("geolocation"),
  );
  let same = site("https", "example.com", None);
  assert!(allows(origin, allow_li, same, ask));
  // The scheme is part of the origin.
  assert!(!allows(
    origin,
    allow_li,
    site("http", "example.com", None),
    ask
  ));
  // So is the host. A name that only ends the same is another host.
  assert!(!allows(
    origin,
    allow_li,
    site("https", "www.example.com", None),
    ask
  ));
  assert!(!allows(
    origin,
    allow_li,
    site("https", "notexample.com", None),
    ask
  ));
  // So is the port: one that is written is not one left out.
  assert!(!allows(
    origin,
    allow_li,
    site("https", "example.com", Some(8443)),
    ask
  ));
}

#[test]
fn a_default_port_is_no_port() {
  // The engine of URLs reports the default port of a scheme where the page
  // left the port out. To the engine the two are one origin.
  let (allow_li, ask) = (&["camera"][..], Ask::Perm("camera"));
  let left_out = site("https", "example.com", None);
  let reported = site("https", "example.com", Some(443));
  for origin in [
    "https://example.com",
    "https://example.com:443",
    "HTTPS://EXAMPLE.COM:443",
  ] {
    assert!(allows(origin, allow_li, left_out, ask), "{origin}");
    assert!(allows(origin, allow_li, reported, ask), "{origin}");
    // Another port is another origin.
    assert!(
      !allows(
        origin,
        allow_li,
        site("https", "example.com", Some(8443)),
        ask
      ),
      "{origin}"
    );
    // The default port of another scheme is a port.
    assert!(
      !allows(
        origin,
        allow_li,
        site("http", "example.com", Some(443)),
        ask
      ),
      "{origin}"
    );
  }
  // 443 written for http is a port, and 80 is not.
  let http = site("http", "example.com", Some(443));
  assert!(allows("http://example.com:443", allow_li, http, ask));
  assert!(!allows("http://example.com:80", allow_li, http, ask));
  assert!(allows(
    "http://example.com:80",
    allow_li,
    site("http", "example.com", None),
    ask
  ));
  // Under any scheme, a port written is that port: 443 is what https leaves
  // out, and 80 is what http leaves out.
  for site in [http, reported, left_out] {
    assert!(allows("*://example.com:443", allow_li, site, ask));
  }
  let http_left_out = site("http", "example.com", None);
  assert!(allows("*://example.com:80", allow_li, http_left_out, ask));
  assert!(!allows("*://example.com:80", allow_li, reported, ask));
  assert!(!allows("*://example.com:443", allow_li, http_left_out, ask));
  // A scheme that leaves no port out: one written is one the origin has.
  let app = site("app", "sysinfo", None);
  assert!(!allows("*://sysinfo:7", allow_li, app, ask));
  assert!(allows("*://sysinfo", allow_li, app, ask));
}

#[test]
fn a_port_is_written_left_out_or_any() {
  let port = Some(8080);
  let (written, left_out) = (
    site("http", "localhost", port),
    site("http", "localhost", None),
  );
  let ask = Ask::Perm("midi");
  assert!(allows("http://localhost:8080", &["*"], written, ask));
  assert!(!allows("http://localhost:8080", &["*"], left_out, ask));
  assert!(!allows("http://localhost", &["*"], written, ask));
  assert!(allows("http://localhost:*", &["*"], written, ask));
  assert!(allows("http://localhost:*", &["*"], left_out, ask));
}

#[test]
fn a_scheme_is_written_or_any() {
  let (origin, allow_li, ask) = ("*://example.com", &["*"][..], Ask::Perm("midi"));
  assert!(allows(
    origin,
    allow_li,
    site("http", "example.com", None),
    ask
  ));
  assert!(allows(
    origin,
    allow_li,
    site("https", "example.com", None),
    ask
  ));
  assert!(!allows(
    origin,
    allow_li,
    site("https", "example.com", Some(4433)),
    ask
  ));
}

#[test]
fn a_domain_takes_what_is_under_it_and_not_itself() {
  let (origin, allow_li, ask) = ("*://*.example.com:*", &["camera"][..], Ask::Perm("camera"));
  assert!(allows(
    origin,
    allow_li,
    site("https", "app.example.com", None),
    ask
  ));
  assert!(allows(
    origin,
    allow_li,
    site("http", "a.b.example.com", Some(8080)),
    ask
  ));
  assert!(!allows(
    origin,
    allow_li,
    site("https", "example.com", None),
    ask
  ));
  assert!(!allows(
    origin,
    allow_li,
    site("https", "notexample.com", None),
    ask
  ));
  assert!(!allows(
    origin,
    allow_li,
    site("https", "example.com.evil.test", None),
    ask
  ));
}

#[test]
fn a_domain_matches_the_case_of_the_host() {
  // The pattern stores the domain in the lower case, and the host of a URL
  // may not be: the tail compares without case.
  let mixed = site("https", "Sub.Example.COM", None);
  let ask = Ask::Perm("camera");
  assert!(allows("*://*.example.com:*", &["camera"], mixed, ask));
  assert!(policy(&[("*://*.example.com:*", &["camera"])]).trusted(mixed));
  // A host that only ends the same is another host.
  assert!(!allows(
    "*://*.example.com:*",
    &["camera"],
    site("https", "EvilExample.COM", None),
    ask
  ));
}

#[test]
fn a_permission_is_one_bit_of_its_rule() {
  let origin = site("https", "example.com", None);
  // The first and the last name of the vocabulary, and a pair in between.
  for name in ["ar", "camera", "window-management"] {
    assert!(
      allows("https://example.com", &[name], origin, Ask::Perm(name)),
      "{name}"
    );
  }
  // A name is its own bit alone.
  assert!(!allows(
    "https://example.com",
    &["ar"],
    origin,
    Ask::Perm("window-management")
  ));
  assert!(!allows(
    "https://example.com",
    &["window-management"],
    origin,
    Ask::Perm("ar")
  ));
  // The bits of a rule join over its names, as over the rules.
  let both = policy(&[("https://example.com", &["ar", "window-management"])]);
  assert!(both.allows(origin, Ask::Perm("ar")));
  assert!(both.allows(origin, Ask::Perm("window-management")));
  assert!(!both.allows(origin, Ask::Perm("camera")));
}

#[test]
fn star_every_module_and_one_module_are_three_branches() {
  let origin = site("app", "sysinfo", None);
  // `*` grants every permission and every module.
  assert!(allows("app://*", &["*"], origin, Ask::Module("tray")));
  assert!(allows("app://*", &["*"], origin, Ask::Perm("camera")));
  // `plugin:*` grants every module and no permission.
  assert!(allows(
    "app://*",
    &["plugin:*"],
    origin,
    Ask::Module("tray")
  ));
  assert!(!allows(
    "app://*",
    &["plugin:*"],
    origin,
    Ask::Perm("camera")
  ));
  // `plugin:sysinfo` grants that module alone.
  assert!(allows(
    "app://*",
    &["plugin:sysinfo"],
    origin,
    Ask::Module("sysinfo")
  ));
  assert!(!allows(
    "app://*",
    &["plugin:sysinfo"],
    origin,
    Ask::Module("tray")
  ));
  assert!(!allows(
    "app://*",
    &["plugin:sysinfo"],
    origin,
    Ask::Perm("camera")
  ));
}

#[test]
fn a_host_can_be_empty_or_in_brackets() {
  let (allow_li, ask) = (&["*"][..], Ask::Perm("camera"));
  assert!(allows("file://", allow_li, site("file", "", None), ask));
  assert!(!allows(
    "file://",
    allow_li,
    site("file", "server", None),
    ask
  ));
  let local = site("http", "[::1]", Some(9000));
  assert!(allows("http://[::1]:*", allow_li, local, ask));
  assert!(allows("http://[::1]:9000", allow_li, local, ask));
  assert!(!allows("http://[::1]", allow_li, local, ask));
  // Another address is another host.
  assert!(!allows(
    "http://[::1]:9000",
    allow_li,
    site("http", "[::2]", Some(9000)),
    ask
  ));
  // The default port of an address is no port either.
  assert!(allows(
    "https://[::1]",
    allow_li,
    site("https", "[::1]", Some(443)),
    ask
  ));
}

#[test]
fn an_opaque_or_fenced_site_gets_nothing() {
  let policy = policy(&[("*", &["*"])]);
  let open = site("https", "example.com", None);
  assert!(policy.allows(open, Ask::Perm("camera")));
  assert!(!policy.allows(
    Origin {
      opaque: true,
      ..open
    },
    Ask::Perm("camera")
  ));
  assert!(!policy.allows(
    Origin {
      fenced: true,
      ..open
    },
    Ask::Perm("camera")
  ));
  assert!(!policy.allows(
    Origin {
      opaque: true,
      ..open
    },
    Ask::Module("sysinfo")
  ));
}

#[test]
fn what_the_rules_allow_joins_over_the_rules() {
  let site = site("https", "example.com", None);
  // No rule: nothing.
  assert!(!policy(&[]).allows(site, Ask::Perm("camera")));
  // An empty allow list puts the origin in the table, and no more.
  assert!(!policy(&[("https://example.com", &[])]).allows(site, Ask::Perm("camera")));

  let policy = policy(&[
    ("https://example.com", &["camera"]),
    ("https://*", &["geolocation"]),
    ("*", &["plugin:sysinfo"]),
  ]);
  assert!(policy.allows(site, Ask::Perm("camera")));
  assert!(policy.allows(site, Ask::Perm("geolocation")));
  assert!(policy.allows(site, Ask::Module("sysinfo")));
  assert!(!policy.allows(site, Ask::Perm("microphone")));
  assert!(!policy.allows(site, Ask::Module("tray")));
}

#[test]
fn the_name_star_is_every_name() {
  let site = site("app", "sysinfo", None);
  assert!(allows("app://*", &["*"], site, Ask::Perm("camera")));
  assert!(allows("app://*", &["*"], site, Ask::Module("tray")));
}

#[test]
fn a_module_is_named_or_every_module() {
  let site = site("app", "sysinfo", None);
  assert!(allows(
    "app://*",
    &["plugin:sysinfo"],
    site,
    Ask::Module("sysinfo")
  ));
  assert!(!allows(
    "app://*",
    &["plugin:sysinfo"],
    site,
    Ask::Module("tray")
  ));
  assert!(!allows(
    "app://*",
    &["plugin:sysinfo"],
    site,
    Ask::Perm("camera")
  ));
  assert!(allows("app://*", &["plugin:*"], site, Ask::Module("tray")));
  // Every module is not every permission.
  assert!(!allows("app://*", &["plugin:*"], site, Ask::new("plugin")));
  assert!(!allows("app://*", &["plugin:*"], site, Ask::Perm("camera")));
}

#[test]
fn a_permission_nobody_knows_is_allowed_by_star_alone() {
  let site = site("https", "example.com", None);
  assert!(!allows(
    "https://example.com",
    &["camera"],
    site,
    Ask::Perm("camra")
  ));
  assert!(!allows(
    "https://example.com",
    &["camera", "plugin:*"],
    site,
    Ask::Perm("plugin")
  ));
  // `*` is every name, one the vocabulary does not have too.
  assert!(allows(
    "https://example.com",
    &["*"],
    site,
    Ask::Perm("camra")
  ));
}

#[test]
fn a_name_that_is_nothing_is_allowed_by_nobody() {
  let site = site("app", "sysinfo", None);
  for (allow_li, ask) in [
    (&["*"][..], Ask::Perm("")),
    (&["*"][..], Ask::Module("")),
    (&["plugin:*"][..], Ask::Module("")),
    (&["*"][..], Ask::new("")),
  ] {
    assert!(!allows("app://*", allow_li, site, ask));
  }
}

#[test]
fn a_wrong_origin_pattern_is_the_error() {
  let wrong_li = [
    "",
    "example.com",
    "*.example.com",
    "://example.com",
    "1https://example.com",
    "https://exa*mple.com",
    "https://*example.com",
    "https://app*.example.com",
    "https://*.",
    "https://example..com",
    "https://example.com:99999",
    "https://example.com:0",
    "https://example.com:+80",
    "https://example.com:80x",
    "https://example.com:https",
    "https://[::1",
    "https://[::1]80",
  ];
  for wrong in wrong_li {
    assert!(
      matches!(&error_of(wrong, &["*"]).why, Why::Origin { text, .. } if text == wrong),
      "{wrong}"
    );
  }
  // What the config writes around a pattern is not the pattern.
  assert!(
    Policy::new(&[Rule {
      origin: "  https://example.com ",
      allow_li: &["*"]
    }])
    .is_ok()
  );
}

#[test]
fn a_wrong_name_is_the_error_and_keeps_its_name() {
  let wrong_li = [
    "",
    "camra",
    "Camera",
    "plugin:",
    "plugin:*x",
    "plugin:Sys-info",
    "plugin:1sysinfo",
    "**",
  ];
  for wrong in wrong_li {
    assert_eq!(
      error_of("*", &[wrong]).why,
      Why::Name(wrong.to_owned()),
      "{wrong}"
    );
  }
}

#[test]
fn a_module_name_opens_on_a_letter_or_an_underscore() {
  for name in ["sysinfo", "sys_info", "a1", "_pet"] {
    assert!(
      Policy::new(&[Rule {
        origin: "*",
        allow_li: &[&format!("plugin:{name}")]
      }])
      .is_ok(),
      "{name}"
    );
  }
}

#[test]
fn the_first_wrong_rule_is_the_error() {
  let rule_li = [
    Rule {
      origin: "https://example.com",
      allow_li: &["camera"],
    },
    Rule {
      origin: "app://pet",
      allow_li: &["plugin:pet"],
    },
    Rule {
      origin: "no scheme",
      allow_li: &[],
    },
    Rule {
      origin: "*",
      allow_li: &["camra"],
    },
  ];
  assert_eq!(
    Policy::new(&rule_li).expect_err("the third rule is wrong"),
    PolicyError {
      rule: 3,
      why: Why::Origin {
        text: "no scheme".to_owned(),
        why: "it has no `://`",
      },
    }
  );
}

#[test]
fn the_error_says_what_is_wrong() {
  assert_eq!(
    error_of("app://pet:x", &[]).to_string(),
    "rule 1: `app://pet:x` is not an origin pattern: its port is not one a URL takes"
  );
  assert_eq!(
    error_of("*", &["camra"]).to_string(),
    "rule 1: `camra` is not a permission, a module or `*`"
  );
  assert_eq!(
    error_of("*", &["plugin:Sys-info"]).to_string(),
    "rule 1: `plugin:Sys-info` is not a permission, a module or `*`"
  );
}

#[test]
fn a_rule_marks_its_origins_trusted_and_grants_only_what_it_names() {
  let table = policy(&[("https://app.example.com", &[])]);
  let page = site("https", "app.example.com", None);
  // The origin may have an application window...
  assert!(table.trusted(page));
  // ...and nothing more: the empty allow list grants no name.
  assert!(!table.allows(page, Ask::Perm("camera")));
  assert!(!table.trusted(site("https", "other.example.com", None)));
  // An opaque origin is nobody's, a rule about `*` included.
  let opaque = Origin {
    opaque: true,
    ..page
  };
  assert!(!policy(&[("*", &["camera"])]).trusted(opaque));
}

#[test]
fn a_wildcard_rule_is_trusted() {
  let policy = policy(&[("*", &["camera"])]);
  assert!(policy.trusted(site("https", "somewhere.example", Some(8443))));
  assert!(policy.trusted(site("app", "other", None)));
}

// The interface as the header of the client writes it, built here again so
// that the test looks at it the way C++ does.
#[derive(Clone, Copy)]
#[repr(C)]
struct Text {
  at: *const c_char,
  len: usize,
}

#[repr(C)]
struct RuleIn {
  origin: *const c_char,
  allow_li: *const *const c_char,
}

#[repr(C)]
struct SiteIn {
  scheme: Text,
  host: Text,
  port: u16,
  opaque: bool,
  fenced: bool,
}

unsafe extern "C" {
  fn web0_policy_new(
    rule_li: *const RuleIn,
    rule_count: usize,
    error: *mut c_char,
    error_len: usize,
  ) -> *mut c_void;
  fn web0_policy_free(policy: *mut c_void);
  fn web0_policy_allows(policy: *const c_void, site: *const SiteIn, name: Text) -> bool;
  fn web0_policy_trusted(policy: *const c_void, site: *const SiteIn) -> bool;
}

/// `text` as a C string that stays for the test.
fn c(text: &str) -> CString {
  CString::new(text).expect("no null byte in the text of a test")
}

/// The span of a C string.
fn span(text: &CString) -> Text {
  Text {
    at: text.as_ptr(),
    len: text.as_bytes().len(),
  }
}

/// The names of a rule as the interface takes the list: C strings, null at
/// the end.
fn name_li(allow_li: &[&CString]) -> Vec<*const c_char> {
  allow_li
    .iter()
    .map(|name| name.as_ptr())
    .chain(once(null()))
    .collect()
}

#[test]
fn the_interface_builds_answers_and_says_what_is_wrong() {
  let (scheme, host, apex) = (c("https"), c("app.example.com"), c("example.com"));
  let (camera, geolocation, module) = (c("camera"), c("geolocation"), c("plugin:sysinfo"));
  let camera_li = name_li(&[&camera]);
  let geolocation_li = name_li(&[&geolocation]);
  let origin = c("*://*.example.com");
  let rule_li = [
    RuleIn {
      origin: origin.as_ptr(),
      allow_li: camera_li.as_ptr(),
    },
    RuleIn {
      origin: origin.as_ptr(),
      allow_li: geolocation_li.as_ptr(),
    },
  ];
  let mut error = [0; 128];
  let site = SiteIn {
    scheme: span(&scheme),
    host: span(&host),
    port: 0,
    opaque: false,
    fenced: false,
  };
  unsafe {
    let policy = web0_policy_new(
      rule_li.as_ptr(),
      rule_li.len(),
      error.as_mut_ptr(),
      error.len(),
    );
    assert!(!policy.is_null(), "the rules are written right");

    assert!(web0_policy_allows(policy, &site, span(&camera)));
    assert!(web0_policy_allows(policy, &site, span(&geolocation)));
    // The same table says which origins may have an application window.
    assert!(web0_policy_trusted(policy, &site));
    // The domain itself is not under the domain.
    let at_apex = SiteIn {
      host: span(&apex),
      ..site
    };
    assert!(!web0_policy_allows(policy, &at_apex, span(&camera)));
    // A name that no rule has.
    assert!(!web0_policy_allows(policy, &site, span(&module)));
    // What a fenced frame or an opaque page asks for is not allowed, whoever
    // its origin is.
    assert!(!web0_policy_allows(
      policy,
      &SiteIn {
        fenced: true,
        ..site
      },
      span(&camera)
    ));
    assert!(!web0_policy_allows(
      policy,
      &SiteIn {
        opaque: true,
        ..site
      },
      span(&camera)
    ));
    // The engine of URLs reports the default port of the scheme: the same
    // origin.
    assert!(web0_policy_allows(
      policy,
      &SiteIn { port: 443, ..site },
      span(&camera)
    ));
    // A span with no byte is the empty name, which nobody allows. Bytes are
    // named and the pointer is null: no. Text that is not UTF-8: no.
    let nothing = Text { at: null(), len: 0 };
    assert!(!web0_policy_allows(policy, &site, nothing));
    assert!(!web0_policy_allows(
      policy,
      &site,
      Text { at: null(), len: 4 }
    ));
    let mut broken = [u8::MAX as c_char, 0];
    assert!(!web0_policy_allows(
      policy,
      &site,
      Text {
        at: broken.as_mut_ptr(),
        len: 1,
      }
    ));
    // A scheme or a host that is not UTF-8: no.
    assert!(!web0_policy_allows(
      policy,
      &SiteIn {
        scheme: Text {
          at: broken.as_mut_ptr(),
          len: 1
        },
        ..site
      },
      span(&camera)
    ));
    assert!(!web0_policy_allows(
      policy,
      &SiteIn {
        host: Text {
          at: broken.as_mut_ptr(),
          len: 1
        },
        ..site
      },
      span(&camera)
    ));
    // A policy or a site that is missing means no.
    assert!(!web0_policy_allows(null(), &site, span(&camera)));
    assert!(!web0_policy_allows(policy, null(), span(&camera)));
    web0_policy_free(policy);
    web0_policy_free(null_mut());

    // A rule whose list of names is missing is a rule that allows nothing.
    let rule_li = [RuleIn {
      origin: origin.as_ptr(),
      allow_li: null(),
    }];
    let policy = web0_policy_new(
      rule_li.as_ptr(),
      rule_li.len(),
      error.as_mut_ptr(),
      error.len(),
    );
    assert!(!policy.is_null());
    assert!(!web0_policy_allows(policy, &site, span(&camera)));
    web0_policy_free(policy);

    // A wrong rule gives no policy, and the reason in the buffer.
    let (wrong, any) = (c("no scheme"), c("*"));
    let any_li = name_li(&[&any]);
    let rule_li = [RuleIn {
      origin: wrong.as_ptr(),
      allow_li: any_li.as_ptr(),
    }];
    assert!(
      web0_policy_new(
        rule_li.as_ptr(),
        rule_li.len(),
        error.as_mut_ptr(),
        error.len()
      )
      .is_null()
    );
    assert_eq!(
      CStr::from_ptr(error.as_ptr()).to_string_lossy(),
      "rule 1: `no scheme` is not an origin pattern: it has no `://`"
    );

    // A buffer too small for the reason gets the start of it: fifteen bytes,
    // then a null. `c_char` is signed here, so the bytes are cast for the
    // comparison.
    let mut small = [0; 16];
    assert!(
      web0_policy_new(
        rule_li.as_ptr(),
        rule_li.len(),
        small.as_mut_ptr(),
        small.len()
      )
      .is_null()
    );
    assert_eq!(small.map(|byte| byte as u8), *b"rule 1: `no sch\0");
    // No room for a string at all.
    let mut none = [0];
    assert!(
      web0_policy_new(
        rule_li.as_ptr(),
        rule_li.len(),
        none.as_mut_ptr(),
        none.len()
      )
      .is_null()
    );
    assert_eq!(none, [0]);
    assert!(web0_policy_new(rule_li.as_ptr(), rule_li.len(), null_mut(), 0).is_null());

    // An origin whose bytes are not UTF-8 is a wrong rule, and the reason
    // says which.
    let rule_li = [RuleIn {
      origin: broken.as_mut_ptr(),
      allow_li: any_li.as_ptr(),
    }];
    assert!(
      web0_policy_new(
        rule_li.as_ptr(),
        rule_li.len(),
        error.as_mut_ptr(),
        error.len()
      )
      .is_null()
    );
    assert_eq!(
      CStr::from_ptr(error.as_ptr()).to_string_lossy(),
      "rule 1: the origin is not UTF-8"
    );

    // A rule whose origin is missing is a wrong rule, and the reason says so.
    let rule_li = [RuleIn {
      origin: null(),
      allow_li: any_li.as_ptr(),
    }];
    assert!(
      web0_policy_new(
        rule_li.as_ptr(),
        rule_li.len(),
        error.as_mut_ptr(),
        error.len()
      )
      .is_null()
    );
    assert_eq!(
      CStr::from_ptr(error.as_ptr()).to_string_lossy(),
      "rule 1: the origin is missing"
    );

    // A name of an allow list whose bytes are not UTF-8 is a wrong rule too.
    // The second rule has it here, and the reason says so.
    let broken_li = [broken.as_ptr(), null()];
    let rule_li = [
      RuleIn {
        origin: origin.as_ptr(),
        allow_li: any_li.as_ptr(),
      },
      RuleIn {
        origin: origin.as_ptr(),
        allow_li: broken_li.as_ptr(),
      },
    ];
    assert!(
      web0_policy_new(
        rule_li.as_ptr(),
        rule_li.len(),
        error.as_mut_ptr(),
        error.len()
      )
      .is_null()
    );
    assert_eq!(
      CStr::from_ptr(error.as_ptr()).to_string_lossy(),
      "rule 2: a name of its allow list is not UTF-8"
    );

    // A reason cut inside a character backs up to its start: the buffer
    // keeps text that is UTF-8. The pattern of this rule is written with a
    // host the vocabulary of hosts does not take.
    let wide = c("https://\u{4f8b}.com");
    let rule_li = [RuleIn {
      origin: wide.as_ptr(),
      allow_li: any_li.as_ptr(),
    }];
    let mut cut = [0; 18];
    assert!(
      web0_policy_new(rule_li.as_ptr(), rule_li.len(), cut.as_mut_ptr(), cut.len()).is_null()
    );
    assert_eq!(cut.map(|byte| byte as u8), *b"rule 1: `https://\0");

    // No rule is a policy that allows nothing, not a missing policy.
    let policy = web0_policy_new(null(), 0, error.as_mut_ptr(), error.len());
    assert!(!policy.is_null());
    assert!(!web0_policy_allows(policy, &site, span(&camera)));
    web0_policy_free(policy);

    // A count with no list is a wrong call, not an empty policy that would
    // deny everything and hide the bug.
    assert!(web0_policy_new(null(), 2, error.as_mut_ptr(), error.len()).is_null());
    assert_eq!(
      CStr::from_ptr(error.as_ptr()).to_string_lossy(),
      "the rules are missing"
    );
  }
}
