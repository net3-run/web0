//! The site of a directory: what it serves, what it keeps out, and the types
//! of its files.

use std::{
  env::temp_dir,
  fs,
  path::PathBuf,
  process::id,
  ptr::{null, null_mut},
  slice::from_raw_parts,
  sync::atomic::{AtomicUsize, Ordering},
};
#[cfg(unix)]
use std::{os::unix::fs::symlink, path::Path};

use web0_core::{Answer, Site, SiteError};

/// A number of its own for each site of a test: the tests run side by side.
static NEXT: AtomicUsize = AtomicUsize::new(0);

/// A site in a directory of its own, which goes when the test ends.
struct TempSite {
  root: PathBuf,
  site: Site,
}

impl TempSite {
  /// A site of the files named, each with what it holds.
  fn new(file_li: &[(&str, &str)]) -> Self {
    let root = temp_dir().join(format!(
      "web0_core_test_{}_{}",
      id(),
      NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    let _ = fs::remove_dir_all(&root);
    fs::create_dir_all(&root).expect("a directory");
    for (name, text) in file_li {
      let at = root.join(name);
      if let Some(dir) = at.parent() {
        fs::create_dir_all(dir).expect("a directory");
      }
      fs::write(&at, text).expect("a file");
    }
    let site = Site::new(&root).expect("the directory is a site");
    Self { root, site }
  }

  fn read(&self, path: &str) -> Answer {
    self.site.read(path)
  }

  /// The text of a file the site serves, or the answer that it is not one.
  fn text(&self, path: &str) -> Result<String, String> {
    match self.read(path) {
      Answer::File { bytes, .. } => Ok(String::from_utf8(bytes).expect("the text of a test")),
      Answer::Dir => Err("a directory".into()),
      Answer::Missing { why, .. } => Err(why.into()),
    }
  }

  /// Why the site refuses a path: one that is served, or one that is only
  /// absent, is a failure of the test.
  fn denied(&self, path: &str) -> String {
    match self.read(path) {
      Answer::Missing { why, denied } => {
        assert!(denied, "`{path}` is refused: {why}");
        why.into()
      }
      Answer::File { .. } => panic!("`{path}` is served, and it is not to be"),
      Answer::Dir => panic!("`{path}` is a directory, and it is not to be"),
    }
  }

  /// Why a path of the site is not there: one that is refused is a failure of
  /// the test.
  fn absent(&self, path: &str) -> String {
    match self.read(path) {
      Answer::Missing { why, denied } => {
        assert!(!denied, "`{path}` is absent: {why}");
        why.into()
      }
      Answer::File { .. } => panic!("`{path}` is served, and it is not to be"),
      Answer::Dir => panic!("`{path}` is a directory, and it is not to be"),
    }
  }
}

impl Drop for TempSite {
  fn drop(&mut self) {
    let _ = fs::remove_dir_all(&self.root);
  }
}

/// A symbolic link at `from` to `to`.
#[cfg(unix)]
fn link(to: &Path, from: &Path) {
  symlink(to, from).expect("a link");
}

#[test]
fn a_root_names_the_site_and_its_index() {
  let site = TempSite::new(&[
    ("index.html", "root"),
    ("data.json", "{}"),
    ("sub/index.html", "sub"),
    ("sub/deep/index.html", "deep"),
  ]);
  assert_eq!(site.text("/").ok().as_deref(), Some("root"));
  assert_eq!(site.text("/index.html").ok().as_deref(), Some("root"));
  assert_eq!(site.text("/data.json").ok().as_deref(), Some("{}"));
  assert_eq!(site.text("/sub/").ok().as_deref(), Some("sub"));
  assert_eq!(site.text("/sub/deep/").ok().as_deref(), Some("deep"));
  // Empty segments say nothing about the file they stand among.
  assert_eq!(site.text("//sub///deep//").ok().as_deref(), Some("deep"));
}

#[test]
fn a_directory_without_its_slash_asks_for_it() {
  let site = TempSite::new(&[("index.html", "root"), ("sub/index.html", "sub")]);
  assert!(matches!(site.read("/sub"), Answer::Dir));
}

#[test]
fn a_directory_without_an_index_is_nothing() {
  let site = TempSite::new(&[("empty/readme.txt", "nothing to show")]);
  assert_eq!(site.absent("/empty/"), "it is not there");
}

#[test]
fn a_file_named_with_a_slash_at_its_end_is_nothing() {
  let site = TempSite::new(&[("a.txt", "a")]);
  assert_eq!(site.absent("/a.txt/"), "it is not a directory");
}

#[test]
fn a_name_that_goes_up_from_the_site_is_refused() {
  let site = TempSite::new(&[("index.html", "root")]);
  assert_eq!(site.denied("/../secret"), "it goes up from the site");
  assert_eq!(site.denied("/sub/../../secret"), "it goes up from the site");
  // The same name, encoded, is the same name.
  assert_eq!(site.denied("/%2e%2e/secret"), "it goes up from the site");
  assert_eq!(site.denied("/."), "it goes up from the site");
}

#[test]
fn an_encoded_separator_is_refused() {
  let site = TempSite::new(&[("index.html", "root")]);
  assert_eq!(
    site.denied("/sub%2f..%2fsecret"),
    "it is not a name the site serves"
  );
  assert_eq!(
    site.denied("/sub%5c..%5csecret"),
    "it is not a name the site serves"
  );
}

#[test]
fn a_name_no_file_system_takes_is_refused() {
  let site = TempSite::new(&[("index.html", "root")]);
  for name in ["a|b", "a?b", "a*b", "a<b", "a>b", "a:b", "a\"b", "a%00b"] {
    let path = format!("/{name}");
    assert_eq!(
      site.denied(&path),
      "it is not a name the site serves",
      "`{name}`"
    );
  }
  // A control character, encoded.
  assert_eq!(site.denied("/a%01b"), "it is not a name the site serves");
}

#[test]
fn a_name_that_is_not_text_is_refused() {
  let site = TempSite::new(&[("index.html", "root")]);
  assert_eq!(site.denied("/%ff%fe"), "it is not UTF-8");
}

#[test]
fn an_encoded_name_is_decoded() {
  let site = TempSite::new(&[
    ("index.html", "root"),
    ("a b.txt", "space"),
    ("中文.txt", "chinese"),
    ("100%.txt", "percent"),
  ]);
  assert_eq!(site.text("/a%20b.txt").ok().as_deref(), Some("space"));
  // The bytes of UTF-8, percent-encoded one by one.
  assert_eq!(
    site.text("/%e4%b8%ad%e6%96%87.txt").ok().as_deref(),
    Some("chinese")
  );
  assert_eq!(site.text("/100%25.txt").ok().as_deref(), Some("percent"));
  // An escape that is not one is a character of the name.
  assert_eq!(site.text("/100%.txt").ok().as_deref(), Some("percent"));
}

#[test]
fn a_path_that_is_not_there_is_not_there() {
  let site = TempSite::new(&[("index.html", "root")]);
  assert_eq!(site.absent("/nothing.txt"), "it is not there");
  assert_eq!(site.absent("/sub/nothing/"), "it is not there");
}

#[cfg(unix)]
#[test]
fn a_link_inside_the_site_is_followed_and_one_out_of_it_is_not() {
  let site = TempSite::new(&[("index.html", "root"), ("sub/inner.txt", "inner")]);
  let outside = temp_dir().join(format!("web0_core_outside_{}", id()));
  fs::create_dir_all(&outside).expect("a directory");
  fs::write(outside.join("secret.txt"), "secret").expect("a file");

  link(Path::new("sub/inner.txt"), &site.root.join("inside.txt"));
  link(&outside.join("secret.txt"), &site.root.join("escape.txt"));
  link(&outside, &site.root.join("escape_dir"));

  assert_eq!(site.text("/inside.txt").ok().as_deref(), Some("inner"));
  assert_eq!(site.denied("/escape.txt"), "it is outside the site");
  assert_eq!(
    site.denied("/escape_dir/secret.txt"),
    "it is outside the site"
  );
  assert_eq!(site.denied("/escape_dir"), "it is outside the site");
  assert_eq!(site.denied("/escape_dir/"), "it is outside the site");

  let _ = fs::remove_dir_all(&outside);
}

#[test]
fn a_directory_that_is_not_one_is_no_site() {
  let root = temp_dir().join(format!("web0_core_file_{}", id()));
  fs::write(&root, "not a directory").expect("a file");
  assert_eq!(Site::new(&root).err(), Some(SiteError::NotDir));
  let _ = fs::remove_file(&root);

  let missing = root.join("nothing");
  assert_eq!(Site::new(&missing).err(), Some(SiteError::Missing));
}

#[test]
fn the_type_of_a_file_is_the_one_of_its_extension() {
  let site = TempSite::new(&[
    ("index.html", "<!doctype html>"),
    ("app.js", ""),
    ("app.mjs", ""),
    ("core.wasm", ""),
    ("app.webmanifest", "{}"),
    ("page.PNG", ""),
    ("page.HTML", ""),
    ("core.WASM", ""),
    ("long.abcdefghijkl", ""),
    ("text.txt", ""),
    ("data.bin", ""),
    ("none", ""),
  ]);
  let mime = |path: &str| match site.read(path) {
    Answer::File { mime, charset, .. } => (mime, charset),
    _ => panic!("`{path}` is a file of the site"),
  };
  assert_eq!(mime("/index.html"), ("text/html", Some("utf-8")));
  assert_eq!(mime("/app.js"), ("text/javascript", Some("utf-8")));
  assert_eq!(mime("/app.mjs"), ("text/javascript", Some("utf-8")));
  assert_eq!(mime("/core.wasm"), ("application/wasm", None));
  assert_eq!(
    mime("/app.webmanifest"),
    ("application/manifest+json", None)
  );
  // The extension of a name knows nothing of its case.
  assert_eq!(mime("/page.PNG"), ("image/png", None));
  assert_eq!(mime("/page.HTML"), ("text/html", Some("utf-8")));
  assert_eq!(mime("/core.WASM"), ("application/wasm", None));
  assert_eq!(mime("/text.txt"), ("text/plain", Some("utf-8")));
  assert_eq!(mime("/data.bin"), ("application/octet-stream", None));
  // No extension, and one past the width of the table: neither is a type.
  assert_eq!(mime("/none"), ("application/octet-stream", None));
  assert_eq!(
    mime("/long.abcdefghijkl"),
    ("application/octet-stream", None)
  );
}

/// The C interface, as the client declares it: the layout is the contract.
mod c {
  use std::ffi::{c_char, c_void};

  #[derive(Clone, Copy)]
  #[repr(C)]
  pub struct Text {
    pub at: *const c_char,
    pub len: usize,
  }

  #[repr(C)]
  pub struct Answer {
    pub kind: i32,
    pub mime: Text,
    pub charset: Text,
    pub at: *mut u8,
    pub len: usize,
    pub why: Text,
    pub denied: i32,
  }

  unsafe extern "C" {
    pub fn web0_site_new(root: Text, error: *mut Text) -> *mut c_void;
    pub fn web0_site_free(handle: *mut c_void);
    pub fn web0_site_read(handle: *const c_void, path: Text) -> Answer;
    pub fn web0_site_answer_free(answer: *mut Answer);
  }
}

/// A text as the C interface takes it.
fn text(text: &str) -> c::Text {
  c::Text {
    at: text.as_ptr().cast(),
    len: text.len(),
  }
}

/// What a text of the C interface holds.
fn span(text: c::Text) -> String {
  let bytes = unsafe { from_raw_parts(text.at.cast::<u8>(), text.len) };
  String::from_utf8(bytes.to_vec()).expect("the text of the engine")
}

#[test]
fn the_client_has_the_site_through_the_c_interface() {
  let site = TempSite::new(&[("index.html", "root"), ("sub/index.html", "sub")]);
  let root = site.root.to_str().expect("the path of a test");
  let mut error = text("");
  let handle = unsafe { c::web0_site_new(text(root), &mut error) };
  assert!(!handle.is_null());

  // The index of the site, as the client reads it.
  let mut answer = unsafe { c::web0_site_read(handle, text("/")) };
  assert_eq!(answer.kind, 0);
  assert_eq!(span(answer.mime), "text/html");
  assert_eq!(span(answer.charset), "utf-8");
  assert_eq!(answer.denied, 0);
  let bytes = unsafe { from_raw_parts(answer.at, answer.len) };
  assert_eq!(bytes, b"root");
  unsafe { c::web0_site_answer_free(&mut answer) };
  // The call is the same for an answer of nothing.
  unsafe { c::web0_site_answer_free(&mut answer) };

  // A directory, and a path the site refuses.
  let answer = unsafe { c::web0_site_read(handle, text("/sub")) };
  assert_eq!(answer.kind, 1);
  assert_eq!(answer.at, null_mut());
  let answer = unsafe { c::web0_site_read(handle, text("/../secret")) };
  assert_eq!(answer.kind, 2);
  assert_eq!(answer.denied, 1);
  assert_eq!(span(answer.why), "it goes up from the site");

  // A path that is not text.
  let answer = unsafe {
    c::web0_site_read(
      handle,
      c::Text {
        at: b"\xff".as_ptr().cast(),
        len: 1,
      },
    )
  };
  assert_eq!(answer.kind, 2);
  assert_eq!(span(answer.why), "its name is not UTF-8");

  unsafe { c::web0_site_free(handle) };
  unsafe { c::web0_site_free(null_mut()) };

  // No handle, and the reason.
  let missing = site.root.join("nothing");
  let missing = missing.to_str().expect("the path of a test");
  let handle = unsafe { c::web0_site_new(text(missing), &mut error) };
  assert!(handle.is_null());
  assert_eq!(span(error), "it is not there");

  // A site that is not open serves nothing.
  let answer = unsafe { c::web0_site_read(null(), text("/")) };
  assert_eq!(answer.kind, 2);
  assert_eq!(answer.denied, 1);
}
