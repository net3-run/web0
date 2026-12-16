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
use tar::{Archive, Builder};
use web0_cfg::target::Target;
use web0_engine::{
  EXIT_ARG, EXIT_CACHE, EXIT_FETCH, Engine, Error, FileMeta, Index, Meta, Mode, Origin, Package,
  Request, cache, fetch, pack, supply,
};
use zstd::stream::{encode_all, read::Decoder};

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

/// Serves one package under the index of its version.
fn serve_package(
  ver: &str,
  key: &str,
  target: Target,
  mode: Mode,
  name: &str,
  archive: Vec<u8>,
) -> String {
  let package = Package {
    version: ver.into(),
    target,
    mode,
    build_key: key.into(),
    file: name.into(),
    sha256: digest(&archive),
  };
  let index = Index {
    package_li: vec![package],
  }
  .text()
  .unwrap()
  .into_bytes();
  serve(vec![
    (format!("/{ver}/engine.nt"), index),
    (format!("/{ver}/{name}"), archive),
  ])
}

/// Rebuilds a flat tree as the `.tar.zst` a mirror would serve.
fn tar_zst(dir: &Path) -> Vec<u8> {
  let mut name_li: Vec<_> = fs::read_dir(dir)
    .unwrap()
    .map(|entry| entry.unwrap().file_name())
    .collect();
  name_li.sort();
  let mut tar = Vec::new();
  {
    let mut builder = Builder::new(&mut tar);
    for name in name_li {
      builder
        .append_path_with_name(dir.join(&name), &name)
        .unwrap();
    }
    builder.finish().unwrap();
  }
  encode_all(&tar[..], 3).unwrap()
}

/// A tar header of any name and type, with a NUL-terminated octal field.
fn tar_header(name: &[u8], size: u64, kind: u8, link: &[u8]) -> Vec<u8> {
  let mut head = vec![0u8; 512];
  head[..name.len()].copy_from_slice(name);
  head[157..157 + link.len()].copy_from_slice(link);
  octal(&mut head[100..108], 0o644);
  octal(&mut head[124..136], size);
  head[156] = kind;
  head[257..263].copy_from_slice(b"ustar\0");
  head[263..265].copy_from_slice(b"00");
  head[148..156].fill(b' ');
  let sum: u64 = head.iter().map(|&byte| u64::from(byte)).sum();
  octal(&mut head[148..156], sum);
  head
}

fn octal(slot: &mut [u8], val: u64) {
  let width = slot.len() - 1;
  let text = format!("{val:0width$o}");
  slot[..width].copy_from_slice(text.as_bytes());
  slot[width] = 0;
}

fn tar_file(name: &[u8], data: &[u8]) -> Vec<u8> {
  let mut out = tar_header(name, data.len() as u64, b'0', b"");
  out.resize(512 + data.len(), 0);
  out[512..].copy_from_slice(data);
  out.resize(512 + data.len().div_ceil(512) * 512, 0);
  out.extend([0u8; 1024]);
  out
}

fn tar_symlink(name: &[u8], target: &[u8]) -> Vec<u8> {
  let mut out = tar_header(name, 0, b'2', target);
  out.extend([0u8; 1024]);
  out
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
fn rejects_a_file_that_does_not_match_its_digest() {
  let (_src, mirror) = mirror();
  let pkg = Temp::new("fetch_digest_pkg");
  let packed = pkg.path().join("pkg.tar.zst");
  fs::write(&packed, &mirror.archive).unwrap();
  let tree = Temp::new("fetch_digest_tree");
  let file = fs::File::open(&packed).unwrap();
  let decoder = Decoder::new(file).unwrap();
  Archive::new(decoder).unpack(tree.path()).unwrap();
  fs::write(tree.path().join("web0.pak"), b"tampered").unwrap();
  let archive = tar_zst(tree.path());
  let base = serve_package(
    mirror.ver,
    mirror.key,
    mirror.target,
    mirror.mode,
    &mirror.name,
    archive,
  );
  let root = Temp::new("fetch_digest_cache");
  let req = request(mirror.ver, mirror.target, mirror.mode, mirror.key, &base);
  let err = fetch::pull(root.path(), &req).unwrap_err();
  assert_eq!(err.code(), EXIT_FETCH);
  assert!(matches!(err, Error::Hash { .. }), "{err}");
  assert!(!cache::dir(root.path(), &req).exists());
  assert!(!root.path().join(".tmp").exists());
}

#[test]
fn rejects_entries_that_leave_the_tree() {
  let (_src, mirror) = mirror();
  let archives = [
    ("fetch_traverse", tar_file(b"../web0.pak", b"x")),
    ("fetch_symlink", tar_symlink(b"web0.pak", b"../escape")),
  ];
  for (tag, tar) in archives {
    let archive = encode_all(&tar[..], 3).unwrap();
    let base = serve_package(
      mirror.ver,
      mirror.key,
      mirror.target,
      mirror.mode,
      &mirror.name,
      archive,
    );
    let root = Temp::new(tag);
    let req = request(mirror.ver, mirror.target, mirror.mode, mirror.key, &base);
    let err = fetch::pull(root.path(), &req).unwrap_err();
    assert_eq!(err.code(), EXIT_FETCH, "{tag}: {err}");
    assert!(matches!(err, Error::Name { .. }), "{tag}: {err}");
    assert!(!cache::dir(root.path(), &req).exists(), "{tag}");
    assert!(!root.path().join(".tmp").exists(), "{tag}");
  }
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
