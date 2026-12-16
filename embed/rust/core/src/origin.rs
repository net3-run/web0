//! Origin patterns: how a rule says whose page it is about.

use crate::error::Why;

/// Where a request comes from, as the engine of URLs has the origin.
#[derive(Clone, Copy, Debug)]
pub struct Origin<'a> {
  /// The scheme, in the lower case.
  pub scheme: &'a str,
  /// The host. IPv6 keeps its brackets, as the engine of URLs writes it.
  pub host: &'a str,
  /// None where the origin has no port. The default port of a scheme is one
  /// an origin leaves out: where the engine of URLs reports it all the same,
  /// the engine makes nothing of it.
  pub port: Option<u16>,
  /// An opaque origin (`data:`, a frame in a sandbox) is nobody's: it
  /// matches no pattern.
  pub opaque: bool,
  /// A frame in a fenced frame is nothing of its own on the screen: it asks
  /// in vain.
  pub fenced: bool,
}

/// One side of an origin as a pattern matches it: any value, or one value.
#[derive(Debug)]
enum Part<T> {
  Any,
  Only(T),
}

impl<T> Part<T> {
  /// Whether the value at the request is the one the part names.
  fn matches_with(&self, is: impl Fn(&T) -> bool) -> bool {
    match self {
      Self::Any => true,
      Self::Only(one) => is(one),
    }
  }
}

/// How a pattern matches a host: any host, one host, or a domain with
/// everything under it.
#[derive(Debug)]
enum Host {
  Any,
  Only(Box<str>),
  /// Everything under a domain, the domain itself left out. Kept with its
  /// leading dot, which is what tells a label from the rest of a name.
  Under(Box<str>),
}

impl Host {
  fn matches(&self, host: &str) -> bool {
    match self {
      Self::Any => true,
      Self::Only(one) => one.as_ref().eq_ignore_ascii_case(host),
      // The stored domain carries its leading dot, so a match on the tail
      // already names a label under it. The bytes compare without case, as
      // the host of a URL is the lower case.
      Self::Under(domain) => host
        .len()
        .checked_sub(domain.len())
        .is_some_and(|at| host.as_bytes()[at..].eq_ignore_ascii_case(domain.as_bytes())),
    }
  }
}

/// An origin pattern of a rule, compiled.
#[derive(Debug)]
pub struct Pattern {
  scheme: Part<Box<str>>,
  host: Host,
  /// A pattern without a port is for an origin without one. A port written is
  /// that port under every scheme, the one a scheme leaves out included.
  port: Part<Option<u16>>,
}

/// What separates a scheme from the rest of an origin.
const SEP: &str = "://";
/// The wildcard: on its own, or in the place of a scheme, a port, or the
/// first label of a host.
const ANY: &str = "*";
/// What a host shares with a domain when it is under it.
const UNDER: &str = "*.";

/// Whether `text` is a domain name: labels of letters, digits, `-` and `_`,
/// with a dot between them and none left out.
fn is_domain(text: &str) -> bool {
  text.split('.').all(|label| {
    !label.is_empty()
      && label
        .bytes()
        .all(|b| b.is_ascii_alphanumeric() || b"-_".contains(&b))
  })
}

/// Whether `text` is a scheme: a letter, then letters, digits, `+`, `-` and `.`.
fn is_scheme(text: &str) -> bool {
  let mut byte_li = text.bytes();
  byte_li.next().is_some_and(|b| b.is_ascii_alphabetic())
    && byte_li.all(|b| b.is_ascii_alphanumeric() || b"+-.".contains(&b))
}

/// Whether `text` is an address in brackets, as a URL writes IPv6.
fn is_address(text: &str) -> bool {
  text.starts_with('[') && text.ends_with(']')
}

/// The port a scheme leaves out of its origins, for the schemes that have
/// one: what the engine of URLs keeps.
fn default_port(scheme: &str) -> Option<u16> {
  const LI: [(&str, u16); 5] = [
    ("http", 80),
    ("https", 443),
    ("ftp", 21),
    ("ws", 80),
    ("wss", 443),
  ];
  LI.iter()
    .find(|(one, _)| one.eq_ignore_ascii_case(scheme))
    .map(|(_, port)| *port)
}

/// The port of an origin as the patterns compare it: the default port of its
/// scheme is none.
fn port_of(scheme: &str, port: Option<u16>) -> Option<u16> {
  port.filter(|port| default_port(scheme) != Some(*port))
}

impl Pattern {
  /// Compiles `text`, a pattern as the config writes it.
  pub fn new(text: &str) -> Result<Self, Why> {
    let text = text.trim();
    let bad = |why| Err(Why::origin(text, why));
    if text == ANY {
      return Ok(Self {
        scheme: Part::Any,
        host: Host::Any,
        port: Part::Any,
      });
    }
    let Some((scheme_text, authority)) = text.split_once(SEP) else {
      return bad("it has no `://`");
    };
    let scheme = if scheme_text == ANY {
      Part::Any
    } else if is_scheme(scheme_text) {
      Part::Only(scheme_text.to_ascii_lowercase().into_boxed_str())
    } else {
      return bad("it is not a scheme before `://`");
    };
    let (host_text, port_text) = split_authority(authority).ok_or_else(|| {
      Why::origin(
        text,
        "a host in brackets is not closed, or what follows it is not a port",
      )
    })?;
    let port = match port_text {
      "" => Part::Only(None),
      ANY => Part::Any,
      // A URL takes digits for a port, and a port is not 0.
      written => {
        let port = written
          .parse::<u16>()
          .ok()
          .filter(|port| *port != 0 && written.bytes().all(|b| b.is_ascii_digit()))
          .ok_or_else(|| Why::origin(text, "its port is not one a URL takes"))?;
        Part::Only(Some(port))
      }
    };
    let host = if host_text == ANY {
      Host::Any
    } else if let Some(domain) = host_text.strip_prefix(UNDER) {
      if !is_domain(domain) {
        return bad("`*.` wants a domain name after it");
      }
      Host::Under(format!(".{domain}").to_ascii_lowercase().into_boxed_str())
    } else if host_text.contains(ANY) {
      return bad("`*` stands alone, or opens a host as `*.`");
    } else if !(host_text.is_empty() || is_domain(host_text) || is_address(host_text)) {
      // An origin has a domain name for its host, or an address in brackets.
      // The file scheme has none.
      return bad("its host is not a domain name, an address in brackets, or nothing");
    } else {
      Host::Only(host_text.to_ascii_lowercase().into_boxed_str())
    };
    Ok(Self { scheme, host, port })
  }

  /// Whether the request comes from a page the pattern is about.
  pub(crate) fn matches(&self, origin: Origin<'_>) -> bool {
    !origin.opaque
      && !origin.fenced
      && self
        .scheme
        .matches_with(|one| one.as_ref().eq_ignore_ascii_case(origin.scheme))
      && self.host.matches(origin.host)
      && self.port_matches(origin)
  }

  /// Whether the port of the request is the one the pattern names. An origin
  /// without a port has the one its scheme leaves out, where the scheme has
  /// one.
  fn port_matches(&self, origin: Origin<'_>) -> bool {
    match &self.port {
      Part::Any => true,
      Part::Only(None) => port_of(origin.scheme, origin.port).is_none(),
      Part::Only(Some(port)) => match origin.port {
        Some(one) => one == *port,
        None => default_port(origin.scheme) == Some(*port),
      },
    }
  }
}

/// The authority of a pattern into its host and the text of its port, which
/// is empty where there is none. A host in brackets keeps the colons it has.
/// None where the brackets do not close, or where what follows them is not a
/// port.
fn split_authority(authority: &str) -> Option<(&str, &str)> {
  if let Some(inside) = authority.strip_prefix('[') {
    let end = inside.find(']')?;
    let after = &inside[end + 1..];
    return match after.as_bytes().first() {
      None => Some((&authority[..end + 2], "")),
      Some(b':') => Some((&authority[..end + 2], &after[1..])),
      Some(_) => None,
    };
  }
  match authority.rsplit_once(':') {
    Some((host, port)) => Some((host, port)),
    None => Some((authority, "")),
  }
}
