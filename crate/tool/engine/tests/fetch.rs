use std::{
  env, fs,
  io::{Read, Write},
  net::TcpListener,
  path::{Path, PathBuf},
  process,
  sync::atomic::{AtomicU64, Ordering},
  thread,
};

use sha2::{Digest, Sha256};
use web0_cfg::target::Target;
use web0_engine::{
  EXIT_ARG, EXIT_CACHE, EXIT_FETCH, Engine, FileMeta, Index, Meta, Mode, Origin, Package, Request,
  cache, fetch, pack, supply,
};

static SEQ: AtomicU64 = AtomicU64::new(0);

struct Temp(PathBuf);

impl Temp {
  fn new(tag: &str) -> Self {
    let dir = env::temp_dir().join(format!(
      "web0_engine_{tag}_{}_{}",
      process::id(),
      SEQ.fetch_add(1, Ordering::Relaxed)
    ));
    fs::create_dir_all(&dir).unwrap();
    Self(dir)
  }

  fn path(&self) -> &Path {
    &self.0
  }
}

impl Drop for Temp {
  fn drop(&mut self) {
    let _ = fs::remove_dir_all(&self.0);
  }
}

fn digest(data: &[u8]) -> String {
  const HEX: &[u8; 16] = b"0123456789abcdef";
  let data = Sha256::digest(data);
  let mut out = String::with_capacity(data.len() * 2);
  for byte in data {
    out.push(HEX[(byte >> 4) as usize] as char);
    out.push(HEX[(byte & 0xf) as usize] as char);
  }
  out
}

fn write_file(dir: &Path, name: &str, data: &[u8]) -> FileMeta {
  fs::write(dir.join(name), data).unwrap();
  FileMeta {
    name: name.into(),
    sha256: digest(data),
  }
}

fn fixture(dir: &Path, ver: &str, target: Target, mode: Mode, key: &str) -> Engine {
  let mut file_li = Vec::new();
  for name in [
    "web0_engine.h",
    "web0.pak",
    "icudtl.dat",
    "v8_context_snapshot.bin",
  ] {
    file_li.push(write_file(dir, name, name.as_bytes()));
  }
  file_li.push(write_file(dir, mode.lib_name(target), b"library"));
  let meta = Meta {
    version: ver.into(),
    target,
    mode,
    build_key: key.into(),
    file_li,
  };
  meta.write(dir).unwrap();
  Engine::open(dir).unwrap()
}

/// A loopback HTTP server; the thread lives until the test process exits.
fn serve(route_li: Vec<(String, Vec<u8>)>) -> String {
  let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
  let addr = listener.local_addr().unwrap();
  thread::spawn(move || {
    loop {
      let Ok((mut stream, _)) = listener.accept() else {
        return;
      };
      let mut head = Vec::new();
      let mut buf = [0u8; 1024];
      loop {
        let read = stream.read(&mut buf).unwrap_or(0);
        if read == 0 {
          break;
        }
        head.extend_from_slice(&buf[..read]);
        if head.windows(4).any(|line| line == b"\r\n\r\n") {
          break;
        }
      }
      let request = String::from_utf8_lossy(&head);
      let path = request
        .lines()
        .next()
        .and_then(|line| line.split(' ').nth(1))
        .unwrap_or("/");
      let (status, body) = match route_li.iter().find(|(at, _)| at.as_str() == path) {
        Some((_, body)) => ("200 OK", body.as_slice()),
        None => ("404 Not Found", &[][..]),
      };
      write!(
        stream,
        "HTTP/1.1 {status}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
        body.len()
      )
      .unwrap();
      stream.write_all(body).unwrap();
    }
  });
  format!("http://{addr}")
}

fn request<'a>(
  ver: &'a str,
  target: Target,
  mode: Mode,
  key: &'a str,
  mirror: &'a str,
) -> Request<'a> {
  Request {
    ver,
    target,
    mode,
    build_key: key,
    feature_li: &[],
    mirror,
  }
}

struct Mirror {
  ver: &'static str,
  key: &'static str,
  target: Target,
  mode: Mode,
  name: String,
  archive: Vec<u8>,
  index: Vec<u8>,
}

fn mirror() -> (Temp, Mirror) {
  let ver = "148.0.0";
  let key = "148.0.0-aarch64-apple-darwin-0123456789ab";
  let target = Target::MacArm64;
  let mode = Mode::Dylib;
  let src = Temp::new("fetch_src");
  let engine = fixture(src.path(), ver, target, mode, key);
  let out = Temp::new("fetch_pkg");
  let packed = pack::pack(&engine, out.path()).unwrap();
  let name = packed
    .archive
    .file_name()
    .unwrap()
    .to_str()
    .unwrap()
    .to_owned();
  let archive = fs::read(&packed.archive).unwrap();
  let package = Package {
    version: ver.into(),
    target,
    mode,
    build_key: key.into(),
    file: name.clone(),
    sha256: digest(&archive),
  };
  let index = Index {
    package_li: vec![package],
  }
  .text()
  .unwrap()
  .into_bytes();
  (
    src,
    Mirror {
      ver,
      key,
      target,
      mode,
      name,
      archive,
      index,
    },
  )
}

#[test]
fn downloads_index_and_package() {
  let (_src, mirror) = mirror();
  let base = serve(vec![
    (format!("/{}/engine.nt", mirror.ver), mirror.index.clone()),
    (
      format!("/{}/{}", mirror.ver, mirror.name),
      mirror.archive.clone(),
    ),
  ]);
  let root = Temp::new("fetch_cache");
  let req = request(mirror.ver, mirror.target, mirror.mode, mirror.key, &base);
  let got = fetch::pull(root.path(), &req).unwrap();
  assert_eq!(got.dir, cache::dir(root.path(), &req));
  assert_eq!(got.meta.version, mirror.ver);
  assert_eq!(got.meta.build_key, mirror.key);
  for file in &got.meta.file_li {
    let data = fs::read(got.dir.join(&file.name)).unwrap();
    assert_eq!(digest(&data), file.sha256);
  }
}

#[test]
fn rejects_a_tampered_package() {
  let (_src, mut mirror) = mirror();
  let last = mirror.archive.len() - 1;
  mirror.archive[last] ^= 0xff;
  let base = serve(vec![
    (format!("/{}/engine.nt", mirror.ver), mirror.index),
    (format!("/{}/{}", mirror.ver, mirror.name), mirror.archive),
  ]);
  let root = Temp::new("fetch_tamper");
  let req = request(mirror.ver, mirror.target, mirror.mode, mirror.key, &base);
  let err = fetch::pull(root.path(), &req).unwrap_err();
  assert_eq!(err.code(), EXIT_FETCH);
  assert!(!cache::dir(root.path(), &req).exists());
  assert!(!root.path().join(".tmp").exists());
}

#[test]
fn reports_a_missing_package() {
  let (_src, mirror) = mirror();
  let base = serve(vec![(format!("/{}/engine.nt", mirror.ver), mirror.index)]);
  let root = Temp::new("fetch_404");
  let req = request(mirror.ver, mirror.target, mirror.mode, mirror.key, &base);
  let err = fetch::pull(root.path(), &req).unwrap_err();
  assert_eq!(err.code(), EXIT_FETCH);
  assert!(!cache::dir(root.path(), &req).exists());
}

#[test]
fn index_without_the_build_key_is_an_error() {
  let (_src, mirror) = mirror();
  let base = serve(vec![(format!("/{}/engine.nt", mirror.ver), mirror.index)]);
  let root = Temp::new("fetch_key");
  let key = "148.0.0-aarch64-apple-darwin-ffffffffffff";
  let req = request(mirror.ver, mirror.target, mirror.mode, key, &base);
  let err = fetch::pull(root.path(), &req).unwrap_err();
  assert_eq!(err.code(), EXIT_FETCH);
  assert!(err.to_string().contains(key));
  assert!(!cache::dir(root.path(), &req).exists());
}

#[test]
fn engine_dir_is_checked_in_place() {
  let ver = "148.0.0";
  let key = "148.0.0-aarch64-apple-darwin-0123456789ab";
  let target = Target::MacArm64;
  let mode = Mode::Dylib;
  let src = Temp::new("engine_dir");
  fixture(src.path(), ver, target, mode, key);
  let root = Temp::new("engine_dir_cache");
  let req = request(ver, target, mode, key, "");
  let got = supply(root.path(), &req, Origin::Dir(src.path())).unwrap();
  assert_eq!(got.dir, src.path());
  assert!(!cache::dir(root.path(), &req).exists());

  let wrong = request(ver, Target::MacX64, mode, key, "");
  let err = supply(root.path(), &wrong, Origin::Dir(src.path())).unwrap_err();
  assert_eq!(err.code(), EXIT_CACHE);
  assert!(err.to_string().contains("aarch64-apple-darwin"));

  fs::remove_file(src.path().join("web0.pak")).unwrap();
  let err = supply(root.path(), &req, Origin::Dir(src.path())).unwrap_err();
  assert_eq!(err.code(), EXIT_CACHE);
  assert!(err.to_string().contains("web0.pak"));

  fixture(src.path(), ver, target, mode, key);
  fs::write(src.path().join("icudtl.dat"), b"changed").unwrap();
  let err = supply(root.path(), &req, Origin::Dir(src.path())).unwrap_err();
  assert_eq!(err.code(), EXIT_CACHE);
  assert!(err.to_string().contains("icudtl.dat"));
}

#[test]
fn no_cache_and_no_mirror_lists_the_three_choices() {
  let root = Temp::new("no_source");
  let req = request(
    "148.0.0",
    Target::MacArm64,
    Mode::Dylib,
    "148.0.0-aarch64-apple-darwin-0123456789ab",
    "",
  );
  let err = supply(root.path(), &req, Origin::Auto).unwrap_err();
  assert_eq!(err.code(), EXIT_ARG);
  let text = err.to_string();
  assert!(text.contains("--engine-dir"), "{text}");
  assert!(text.contains("--mirror"), "{text}");
  assert!(text.contains("--rebuild"), "{text}");
  assert!(!cache::dir(root.path(), &req).exists());
}
