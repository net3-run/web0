//! The type of a file by the extension of its name.

use std::path::Path;

/// What a file of a type the table does not have is.
const OCTET: &str = "application/octet-stream";

/// The most the extension of a name takes and is still in the table.
const MAX_EXT: usize = 11;

/// The extension, the type, and the encoding where the type has one. Sorted
/// by the extension, for a search by half.
const EXT_LI: &[(&str, &str, &str)] = &[
  ("avif", "image/avif", ""),
  ("bmp", "image/bmp", ""),
  ("css", "text/css", "utf-8"),
  ("csv", "text/csv", "utf-8"),
  ("gif", "image/gif", ""),
  ("htm", "text/html", "utf-8"),
  ("html", "text/html", "utf-8"),
  ("ico", "image/x-icon", ""),
  ("jpeg", "image/jpeg", ""),
  ("jpg", "image/jpeg", ""),
  ("js", "text/javascript", "utf-8"),
  ("json", "application/json", ""),
  ("mjs", "text/javascript", "utf-8"),
  ("mp3", "audio/mpeg", ""),
  ("mp4", "video/mp4", ""),
  ("ogg", "audio/ogg", ""),
  ("otf", "font/otf", ""),
  ("pdf", "application/pdf", ""),
  ("png", "image/png", ""),
  ("svg", "image/svg+xml", "utf-8"),
  ("ttf", "font/ttf", ""),
  ("txt", "text/plain", "utf-8"),
  ("wasm", "application/wasm", ""),
  ("wav", "audio/wav", ""),
  ("webm", "video/webm", ""),
  ("webmanifest", "application/manifest+json", ""),
  ("webp", "image/webp", ""),
  ("woff", "font/woff", ""),
  ("woff2", "font/woff2", ""),
  ("xml", "text/xml", "utf-8"),
];

// Every extension of the table fits the buffer the lookup lower-cases into.
const _: () = {
  let mut at = 0;
  while at < EXT_LI.len() {
    assert!(EXT_LI[at].0.len() <= MAX_EXT);
    at += 1;
  }
};

/// The type of the file at `path`, and the encoding where the type has one.
pub fn of(path: &Path) -> (&'static str, Option<&'static str>) {
  let Some(ext) = path.extension().and_then(|ext| ext.to_str()) else {
    return (OCTET, None);
  };
  if ext.len() > MAX_EXT {
    return (OCTET, None);
  }
  // The extensions of the table are in the lower case: `PNG` is `png`. The
  // extension is text already, and ASCII letters stay text when lowered.
  let mut lower = [0; MAX_EXT];
  for (at, byte) in ext.bytes().enumerate() {
    lower[at] = byte.to_ascii_lowercase();
  }
  match EXT_LI.binary_search_by(|(one, ..)| one.as_bytes().cmp(&lower[..ext.len()])) {
    Ok(at) => {
      let (_, mime, charset) = EXT_LI[at];
      (mime, Some(charset).filter(|charset| !charset.is_empty()))
    }
    Err(_) => (OCTET, None),
  }
}
