use std::{
  env, fs,
  path::{Component, Path, PathBuf},
  process,
  sync::atomic::{AtomicU64, Ordering},
};

use sha2::{Digest, Sha256};
use tar::Archive;
use web0_cfg::target::Target;
use web0_engine::{
  EXIT_CACHE, EXIT_REBUILD, Engine, Error, FileMeta, Meta, Mode, Request, cache, pack, rebuild,
};
use zstd::stream::read::Decoder;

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

fn request<'a>(ver: &'a str, target: Target, mode: Mode, key: &'a str) -> Request<'a> {
  Request {
    ver,
    target,
    mode,
    build_key: key,
    feature_li: &[],
    mirror: "",
  }
}

#[test]
fn packs_and_unpacks_every_file() {
  let ver = "148.0.0";
  let key = "148.0.0-aarch64-apple-darwin-0123456789ab";
  let target = Target::MacArm64;
  let mode = Mode::Dylib;
  let src = Temp::new("pack_src");
  let engine = fixture(src.path(), ver, target, mode, key);
  let out = Temp::new("pack_out");
  let packed = pack::pack(&engine, out.path()).unwrap();
  let name = pack::archive_name(&engine.meta);
  assert_eq!(packed.archive.file_name().unwrap().to_str().unwrap(), name);
  assert_eq!(
    packed.sha256.file_name().unwrap().to_str().unwrap(),
    format!("{name}.sha256")
  );
  let archive = fs::read(&packed.archive).unwrap();
  let sha = fs::read_to_string(&packed.sha256).unwrap();
  assert_eq!(sha, format!("{}  {name}\n", digest(&archive)));

  let unpacked = Temp::new("pack_unpack");
  pack::unpack(&packed.archive, unpacked.path()).unwrap();
  for file in &engine.meta.file_li {
    assert_eq!(
      digest(&fs::read(unpacked.path().join(&file.name)).unwrap()),
      file.sha256
    );
  }
  let again = Engine::open(unpacked.path()).unwrap();
  assert_eq!(again.meta, engine.meta);
  again.check().unwrap();

  let file = fs::File::open(&packed.archive).unwrap();
  let decoder = Decoder::new(file).unwrap();
  let mut tar = Archive::new(decoder);
  let mut name_li = Vec::new();
  for entry in tar.entries().unwrap() {
    let entry = entry.unwrap();
    let path = entry.path().unwrap().into_owned();
    assert!(path.is_relative(), "{path:?}");
    assert!(
      !path.components().any(|part| matches!(
        part,
        Component::Prefix(_) | Component::RootDir | Component::ParentDir
      )),
      "{path:?}"
    );
    let header = entry.header();
    assert_eq!(header.uid().unwrap(), 0);
    assert_eq!(header.gid().unwrap(), 0);
    assert_eq!(header.mtime().unwrap(), 0);
    name_li.push(path.to_string_lossy().into_owned());
  }
  assert_eq!(name_li.len(), engine.meta.file_li.len() + 1);
  assert!(name_li.contains(&"engine_meta.nt".to_owned()));
}

#[test]
fn refuses_an_incomplete_cache() {
  let key = "148.0.0-aarch64-apple-darwin-0123456789ab";
  let src = Temp::new("pack_lack");
  let engine = fixture(src.path(), "148.0.0", Target::MacArm64, Mode::Dylib, key);
  fs::remove_file(src.path().join("web0.pak")).unwrap();
  let out = Temp::new("pack_lack_out");
  let err = pack::pack(&engine, out.path()).unwrap_err();
  assert_eq!(err.code(), EXIT_CACHE);
  assert!(err.to_string().contains("web0.pak"));
  assert_eq!(fs::read_dir(out.path()).unwrap().count(), 0);
}

#[cfg(unix)]
fn repo(tag: &str, key: &str, target: Target, mode: Mode) -> Temp {
  let dir = Temp::new(tag);
  fs::create_dir_all(dir.path().join("script")).unwrap();
  fs::write(dir.path().join("script/build.js"), "// fake").unwrap();
  fs::create_dir_all(dir.path().join("embed/include")).unwrap();
  fs::write(dir.path().join("embed/include/web0_engine.h"), b"header").unwrap();
  let out = dir.path().join("engine/out").join(key);
  fs::create_dir_all(&out).unwrap();
  let lib = mode.lib_name(target);
  fs::write(out.join(lib), b"library").unwrap();
  fs::write(out.join("web0.pak"), b"pak").unwrap();
  fs::write(out.join("icudtl.dat"), b"icu").unwrap();
  fs::write(out.join("v8_context_snapshot.arm64.bin"), b"snap").unwrap();
  if mode == Mode::Static {
    fs::write(out.join("link_flag.json"), b"[\"-ldl\"]").unwrap();
  }
  dir
}

#[cfg(unix)]
fn fake_bun(repo: &Path, key: &str) -> PathBuf {
  use std::os::unix::fs::PermissionsExt;
  let path = repo.join("fake_bun.sh");
  let text = format!(
    "#!/bin/sh\nprintf '%s\\n' \"$@\" > bun_args.txt\n\
     echo 'build key: {key}'\n\
     echo \"args: $PWD/engine/out/{key}/args.gn\"\n"
  );
  fs::write(&path, text).unwrap();
  fs::set_permissions(&path, fs::Permissions::from_mode(0o755)).unwrap();
  path
}

#[cfg(unix)]
#[test]
fn rebuilds_a_dylib_with_the_named_features() {
  let ver = "148.0.0";
  let key = "148.0.0-aarch64-apple-darwin-0123456789ab";
  let target = Target::MacArm64;
  let mode = Mode::Dylib;
  let src = repo("rebuild_dylib", key, target, mode);
  let bun = fake_bun(src.path(), key);
  let root = Temp::new("rebuild_dylib_cache");
  let req = Request {
    ver,
    target,
    mode,
    build_key: key,
    feature_li: &["a", "b"],
    mirror: "",
  };
  let engine = rebuild::build(root.path(), &req, Some(src.path()), Some(&bun)).unwrap();
  assert_eq!(engine.dir, cache::dir(root.path(), &req));
  assert_eq!(engine.meta.build_key, key);
  assert_eq!(engine.lib(), engine.dir.join("libweb0_engine.dylib"));
  assert_eq!(fs::read(engine.lib()).unwrap(), b"library");
  assert!(engine.meta.has("v8_context_snapshot.arm64.bin"));
  assert!(!engine.meta.has("link_flag.json"));
  engine.check().unwrap();

  let args = fs::read_to_string(src.path().join("bun_args.txt")).unwrap();
  let line_li: Vec<&str> = args.lines().collect();
  assert_eq!(
    line_li,
    ["script/build.js", "--features", "a,b", "web0:web0_engine"]
  );

  let hit = cache::find(root.path(), &req).unwrap().unwrap();
  assert_eq!(hit.meta, engine.meta);
}

#[cfg(unix)]
#[test]
fn rebuilds_a_static_library_with_its_link_flags() {
  let ver = "148.0.0";
  let key = "148.0.0-aarch64-apple-darwin-0123456789ab";
  let target = Target::MacArm64;
  let mode = Mode::Static;
  let src = repo("rebuild_static", key, target, mode);
  let bun = fake_bun(src.path(), key);
  let root = Temp::new("rebuild_static_cache");
  let req = Request {
    ver,
    target,
    mode,
    build_key: key,
    feature_li: &["b"],
    mirror: "",
  };
  let engine = rebuild::build(root.path(), &req, Some(src.path()), Some(&bun)).unwrap();
  assert_eq!(engine.lib(), engine.dir.join("libweb0_engine_static.a"));
  assert!(engine.meta.has("link_flag.json"));
  engine.check().unwrap();
  let args = fs::read_to_string(src.path().join("bun_args.txt")).unwrap();
  let line_li: Vec<&str> = args.lines().collect();
  assert_eq!(
    line_li,
    [
      "script/build.js",
      "--features",
      "b",
      "web0:web0_engine_static"
    ]
  );
}

#[test]
fn a_missing_bun_is_a_rebuild_error() {
  let ver = "148.0.0";
  let key = "148.0.0-aarch64-apple-darwin-0123456789ab";
  let target = Target::MacArm64;
  let mode = Mode::Dylib;
  let src = Temp::new("rebuild_nobun");
  fs::create_dir_all(src.path().join("script")).unwrap();
  fs::write(src.path().join("script/build.js"), "// fake").unwrap();
  let root = Temp::new("rebuild_nobun_cache");
  let req = request(ver, target, mode, key);
  let bun = src.path().join("no-such-bun");
  let err = rebuild::build(root.path(), &req, Some(src.path()), Some(&bun)).unwrap_err();
  assert_eq!(err.code(), EXIT_REBUILD);
  assert!(matches!(err, Error::Bun));
  assert!(!cache::dir(root.path(), &req).exists());
}
