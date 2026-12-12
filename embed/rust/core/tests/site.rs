//! The site of a directory: what it serves, what it keeps out, and the types
//! of its files.

use std::{
  env::temp_dir,
  fs,
  io::Read,
  path::PathBuf,
  process::id,
  ptr::{null, null_mut},
  slice::from_raw_parts,
  sync::atomic::{AtomicUsize, Ordering},
};
#[cfg(unix)]
use std::{os::unix::fs::symlink, path::Path};

use web0_core::{Answer, Range, Site, SiteError};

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
    self.site.read(path, Range::default(), false)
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

#[test]
fn a_head_names_the_size_and_reads_nothing() {
  let text = "0123456789".repeat(30 * 1024);
  let site = TempSite::new(&[("big.bin", &text)]);
  match site.site.read("/big.bin", Range::default(), true) {
    Answer::File {
      size,
      len,
      bytes,
      file,
      ..
    } => {
      assert_eq!(size, text.len() as u64);
      assert_eq!(len, 0);
      assert!(bytes.is_empty());
      assert!(file.is_none());
    }
    _ => panic!("`/big.bin` is a file"),
  }
}

#[test]
fn a_range_is_the_bytes_it_names() {
  let site = TempSite::new(&[("data.bin", "0123456789")]);
  let bytes = |range| match site.site.read("/data.bin", range, false) {
    Answer::File {
      size,
      len,
      bytes,
      file,
      ..
    } => {
      assert_eq!(size, 10);
      assert!(file.is_none());
      assert_eq!(len as usize, bytes.len());
      bytes
    }
    _ => panic!("`/data.bin` is a file"),
  };
  assert_eq!(bytes(Range { offset: 2, len: 5 }), b"23456".to_vec());
  assert_eq!(bytes(Range { offset: 7, len: 0 }), b"789".to_vec());
  // An end past the file stops at its end.
  assert_eq!(
    bytes(Range {
      offset: 7,
      len: 100
    }),
    b"789".to_vec()
  );
  // A start past the file has no body, and still names its size.
  assert!(bytes(Range { offset: 20, len: 5 }).is_empty());
}

#[test]
fn a_short_body_is_the_bytes_and_a_long_one_the_file() {
  let short = TempSite::new(&[("small.txt", "hello")]);
  match short.site.read("/small.txt", Range::default(), false) {
    Answer::File {
      size,
      len,
      bytes,
      file,
      ..
    } => {
      assert_eq!((size, len), (5, 5));
      assert_eq!(bytes, b"hello");
      assert!(file.is_none());
    }
    _ => panic!("`/small.txt` is a file"),
  }

  let text = "x".repeat(300 * 1024);
  let long = TempSite::new(&[("big.bin", &text)]);
  match long.site.read("/big.bin", Range::default(), false) {
    Answer::File {
      size,
      len,
      bytes,
      file,
      ..
    } => {
      assert_eq!(size, text.len() as u64);
      assert_eq!(len, size);
      assert!(bytes.is_empty());
      let mut file = file.expect("the open file of a long body");
      let mut head = [0u8; 4];
      file.read_exact(&mut head).expect("the start of the file");
      assert_eq!(&head, b"xxxx");
    }
    _ => panic!("`/big.bin` is a file"),
  }
  // A long range is the file too, and says how much of it the body holds.
  match long.site.read(
    "/big.bin",
    Range {
      offset: 1000,
      len: 0,
    },
    false,
  ) {
    Answer::File {
      size,
      len,
      bytes,
      file,
      ..
    } => {
      assert_eq!(size, text.len() as u64);
      assert_eq!(len, size - 1000);
      assert!(bytes.is_empty());
      assert!(file.is_some());
    }
    _ => panic!("`/big.bin` is a file"),
  }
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
    pub size: u64,
    pub handle: usize,
    pub why: Text,
    pub denied: i32,
  }

  unsafe extern "C" {
    pub fn web0_site_new(root: Text, error: *mut Text) -> *mut c_void;
    pub fn web0_site_free(handle: *mut c_void);
    pub fn web0_site_read(
      handle: *const c_void,
      path: Text,
      offset: u64,
      len: u64,
      head: bool,
    ) -> Answer;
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
  let mut answer = unsafe { c::web0_site_read(handle, text("/"), 0, 0, false) };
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
  let answer = unsafe { c::web0_site_read(handle, text("/sub"), 0, 0, false) };
  assert_eq!(answer.kind, 1);
  assert_eq!(answer.at, null_mut());
  let answer = unsafe { c::web0_site_read(handle, text("/../secret"), 0, 0, false) };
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
      0,
      0,
      false,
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
  let answer = unsafe { c::web0_site_read(null(), text("/"), 0, 0, false) };
  assert_eq!(answer.kind, 2);
  assert_eq!(answer.denied, 1);
}

#[test]
fn the_c_interface_reads_a_range_and_hands_over_a_long_body() {
  let body = "abcdefghij".repeat(40 * 1024);
  let site = TempSite::new(&[("big.bin", &body)]);
  let root = site.root.to_str().expect("the path of a test");
  let mut error = text("");
  let handle = unsafe { c::web0_site_new(text(root), &mut error) };
  assert!(!handle.is_null());

  // A HEAD names the size, and holds no body at all.
  let head = unsafe { c::web0_site_read(handle, text("/big.bin"), 0, 0, true) };
  assert_eq!(head.kind, 0);
  assert_eq!(head.size, body.len() as u64);
  assert_eq!(head.len, 0);
  assert_eq!(head.handle, usize::MAX);

  // A range is its bytes, from an answer that names the whole size.
  let mut range = unsafe { c::web0_site_read(handle, text("/big.bin"), 10, 4, false) };
  assert_eq!(range.size, body.len() as u64);
  assert_eq!(range.len, 4);
  assert_eq!(range.handle, usize::MAX);
  let bytes = unsafe { from_raw_parts(range.at, range.len) };
  assert_eq!(bytes, &body.as_bytes()[10..14]);
  unsafe { c::web0_site_answer_free(&mut range) };

  // A long body is the open file, which the answer free closes.
  let mut all = unsafe { c::web0_site_read(handle, text("/big.bin"), 0, 0, false) };
  assert_eq!(all.size, body.len() as u64);
  assert_eq!(all.len, body.len());
  assert!(all.at.is_null());
  assert!(all.handle != usize::MAX);
  unsafe { c::web0_site_answer_free(&mut all) };

  unsafe { c::web0_site_free(handle) };
}
