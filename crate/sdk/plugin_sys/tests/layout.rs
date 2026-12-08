//! `embed/include/web0_plugin.h` against the declarations of this crate.
//! bindgen reads the header with the libclang of the source tree and a probe
//! compiled from its output reports size, alignment and field offsets; a
//! plugin written in C99 then runs the protocol against a host written here.
//! Without the source tree, bindgen is skipped.

use core::ffi::{c_char, c_void};
use std::{
  cell::Cell,
  env,
  ffi::CStr,
  fs,
  mem::{align_of, offset_of, size_of, zeroed},
  ops::Deref,
  path::{Path, PathBuf},
  process::{Command, id},
  ptr::{null, null_mut},
  sync::OnceLock,
};

use bindgen::Builder;
#[cfg(not(target_os = "windows"))]
use libloading::Library;
use web0_plugin_sys::{
  ABI_VERSION, AddFn, AddObj, Buf, ContextFn, DropFn, ERR_ABI, ERR_ARG, Entry, Env, FnDesc, Future,
  Host, OK, ObjDesc, Plugin, Register, Release, Slot, SlotU, Status, Str, TAG_BOOL, TAG_BUF,
  TAG_F64, TAG_FUTURE, TAG_I32, TAG_I64, TAG_NONE, TAG_PTR, TAG_STR, TAG_U32, TAG_U64, TAG_VALUE,
  THROW, Tag, Value, abi_check, abi_major, field_end, host_check, plugin_check,
};

const HEADER: &str = concat!(
  env!("CARGO_MANIFEST_DIR"),
  "/../../../embed/include/web0_plugin.h"
);
const INCLUDE: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../embed/include");
const PROBE_C: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/c/probe.c");
const PLUGIN_C: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/c/plugin.c");
// The tools of the release tag, once the source tree is synced.
const CLANG: &str = concat!(
  env!("CARGO_MANIFEST_DIR"),
  "/../../../engine/src/third_party/llvm-build/Release+Asserts/bin/clang"
);
const LIBCLANG_DIR: &str = concat!(
  env!("CARGO_MANIFEST_DIR"),
  "/../../../engine/src/third_party/llvm-libclang/lib"
);
// What the C compiler may not let pass.
const STRICT: [&str; 4] = ["-Wall", "-Wextra", "-Werror", "-pedantic"];
// The name of the bindgen test as the harness knows it, and the mark of the
// child that carries the libclang variable.
const SELF: &str = "bindgen_agrees_with_the_declarations";
const CHILD: &str = "WEB0_TEST_LIBCLANG";
// The constants of the header and the ones of this crate, in the print order
// of tests/c/probe.c.
const CONST_LI: &[(&str, Status)] = &[
  ("WEB0_PL_OK", OK),
  ("WEB0_PL_THROW", THROW),
  ("WEB0_PL_ERR_ABI", ERR_ABI),
  ("WEB0_PL_ERR_ARG", ERR_ARG),
  ("WEB0_PL_TAG_NONE", TAG_NONE),
  ("WEB0_PL_TAG_BOOL", TAG_BOOL),
  ("WEB0_PL_TAG_I32", TAG_I32),
  ("WEB0_PL_TAG_U32", TAG_U32),
  ("WEB0_PL_TAG_I64", TAG_I64),
  ("WEB0_PL_TAG_U64", TAG_U64),
  ("WEB0_PL_TAG_F64", TAG_F64),
  ("WEB0_PL_TAG_PTR", TAG_PTR),
  ("WEB0_PL_TAG_BUF", TAG_BUF),
  ("WEB0_PL_TAG_STR", TAG_STR),
  ("WEB0_PL_TAG_VALUE", TAG_VALUE),
  ("WEB0_PL_TAG_FUTURE", TAG_FUTURE),
];

thread_local! {
  // Where the host put the last descriptor it took, as an address.
  static FN: Cell<usize> = const { Cell::new(0) };
  static OBJ: Cell<usize> = const { Cell::new(0) };
}

/// Every type of the header: its C name, the declaration of this crate and
/// its fields.
macro_rules! type_li {
  ($m:ident) => {
    $m! {
      ("web0_pl_status_t", Status, []),
      ("web0_pl_tag_t", Tag, []),
      ("web0_pl_value_t", Value, []),
      ("web0_pl_env_t", *mut Env, []),
      ("web0_pl_future_t", Future, []),
      ("web0_pl_str_t", Str, [data, len]),
      ("web0_pl_buf_t", Buf, [data, len]),
      ("web0_pl_slot_u", SlotU, [b, i32, u32, i64, u64, f64, ptr, buf, str, val, fut]),
      ("web0_pl_slot_t", Slot, [tag, u]),
      ("web0_pl_fn_t", Entry, []),
      ("web0_pl_drop_t", DropFn, []),
      ("web0_pl_fn_desc_t", FnDesc, [abi_version, struct_size, name, arg_tag_li, argc, ret_tag, entry]),
      ("web0_pl_obj_desc_t", ObjDesc, [abi_version, struct_size, type_id, type_name, drop]),
      ("web0_pl_add_fn_t", AddFn, []),
      ("web0_pl_add_obj_t", AddObj, []),
      ("web0_pl_register_t", Register, []),
      ("web0_pl_context_fn_t", ContextFn, []),
      ("web0_pl_release_fn_t", Release, []),
      ("web0_pl_host_t", Host, [abi_version, struct_size, add_fn, add_obj]),
      ("web0_pl_plugin_t", Plugin, [abi_version, struct_size, plugin_name, register_fn, context_created, context_destroyed]),
    }
  };
}

/// The name bindgen gives a field of the header: a primitive-type name
/// carries an extra underscore, the others stay as they are.
fn bg(field: &str) -> &str {
  match field {
    "i32" => "i32_",
    "u32" => "u32_",
    "i64" => "i64_",
    "u64" => "u64_",
    "f64" => "f64_",
    "str" => "str_",
    other => other,
  }
}

/// What this crate declares: [C name, size, alignment, field offsets].
macro_rules! mine {
  ($(($c:literal, $rust:ty, [$($field:ident),*])),* $(,)?) => {
    vec![
      $((
        $c,
        size_of::<$rust>(),
        align_of::<$rust>(),
        vec![$(offset_of!($rust, $field)),*],
      ),)*
    ]
  };
}

/// The `main` of the probe: one line of the same shape per type, then one
/// per constant.
macro_rules! probe {
  ($(($c:literal, $rust:ty, [$($field:ident),*])),* $(,)?) => {
    [
      $(format!(
        "let off_li: Vec<usize> = vec![{}]; \
         println!(\"{c} {{}} {{}} [{{}}]\", size_of::<{c}>(), align_of::<{c}>(), \
         off_li.iter().map(usize::to_string).collect::<Vec<_>>().join(\",\"));",
        {
          let src_li: Vec<String> =
            vec![$(format!("offset_of!({}, {})", $c, bg(stringify!($field)))),*];
          src_li.join(",")
        },
        c = $c,
      ),)*
      CONST_LI
        .iter()
        .map(|(name, _)| format!("println!(\"{name}={{}}\", {name});"))
        .collect::<Vec<_>>()
        .join("\n"),
    ]
    .join("\n")
  };
}

// The host of the tests: it keeps the descriptors a plugin hands over.
unsafe extern "C" fn add_fn(_host: *const Host, desc: *const FnDesc) -> Status {
  FN.set(desc as usize);
  OK
}

unsafe extern "C" fn add_obj(_host: *const Host, desc: *const ObjDesc) -> Status {
  OBJ.set(desc as usize);
  OK
}

unsafe extern "C" fn register(_host: *const Host) -> Status {
  OK
}

/// The table of the host as the tests hand it to a plugin.
const fn host(abi_version: u32, struct_size: u32) -> Host {
  Host {
    abi_version,
    struct_size,
    add_fn: Some(add_fn),
    add_obj: Some(add_obj),
  }
}

/// What a host holds for a plugin: zeroed, with the bytes it allocated.
fn out(struct_size: u32) -> Plugin {
  // SAFETY: every field of a zeroed table is a valid value: 0, NULL, None.
  let mut out: Plugin = unsafe { zeroed() };
  out.struct_size = struct_size;
  out
}

/// The text of a C string of the ABI.
fn text(ptr: *const c_char) -> &'static str {
  // SAFETY: the strings of the ABI are static and end with a zero.
  unsafe { CStr::from_ptr(ptr) }
    .to_str()
    .expect("the names of the ABI are UTF-8")
}

/// A slot holding a `u32`.
const fn slot_u32(n: u32) -> Slot {
  Slot {
    tag: TAG_U32,
    u: SlotU { u32: n },
  }
}

/// A directory of this process under the temporary directory, one per test:
/// the tests of a run share the process. It goes away with the test that
/// made it, a failing one too.
struct Tmp(PathBuf);

impl Deref for Tmp {
  type Target = Path;

  fn deref(&self) -> &Path {
    &self.0
  }
}

impl Drop for Tmp {
  fn drop(&mut self) {
    let _ = fs::remove_dir_all(&self.0);
    // The directory of the process leaves with its last test: the call
    // fails, and is left alone, while another test still sits in it.
    if let Some(parent) = self.0.parent() {
      let _ = fs::remove_dir(parent);
    }
  }
}

/// A directory of a test, under the one of its process.
fn tmp(name: &str) -> Tmp {
  let dir = env::temp_dir().join(format!("web0_plugin_sys_{}/{}", id(), name));
  fs::create_dir_all(&dir).expect("the temporary directory");
  Tmp(dir)
}

/// The path of a file as an argument of a command line.
fn arg(path: &Path) -> &str {
  path.to_str().expect("the path is UTF-8")
}

/// The system root the compiler of the source tree builds against: the
/// tree carries no SDK of its own. None without the tree or without a SDK.
fn sysroot() -> Option<&'static str> {
  static SDK: OnceLock<Option<String>> = OnceLock::new();
  SDK
    .get_or_init(|| {
      if !Path::new(CLANG).exists() {
        return None;
      }
      let out = Command::new("xcrun")
        .args(["--show-sdk-path"])
        .output()
        .ok()?;
      if !out.status.success() {
        return None;
      }
      String::from_utf8(out.stdout)
        .ok()
        .map(|text| text.trim().to_owned())
    })
    .as_ref()
    .map(String::as_str)
}

/// The arguments of a strict build: the language standard, its system
/// root, what the compiler may not let pass, then `tail`.
fn arg_li<'a>(std: &'static str, tail: &'a [&'a str]) -> Vec<&'a str> {
  let sdk_li = sysroot().map(|sdk| ["-isysroot", sdk]);
  [std]
    .into_iter()
    .chain(sdk_li.into_iter().flatten())
    .chain(STRICT)
    .chain(tail.iter().copied())
    .collect()
}

/// Runs a command to the end. Returns its stdout, panics with the output
/// when it fails.
fn run(exe: &Path, arg_li: &[&str]) -> String {
  let out = Command::new(exe)
    .args(arg_li)
    .output()
    .expect("the command runs");
  assert!(
    out.status.success(),
    "{} failed:\n{}\n{}",
    exe.display(),
    String::from_utf8_lossy(&out.stdout),
    String::from_utf8_lossy(&out.stderr)
  );
  String::from_utf8(out.stdout).expect("the output is UTF-8")
}

/// The C compiler of the source tree, else `cc` of the host, else none.
fn clang() -> Option<PathBuf> {
  let own = Path::new(CLANG);
  if own.exists() {
    return Some(own.to_path_buf());
  }
  env::var_os("PATH").and_then(|path| {
    env::split_paths(&path)
      .map(|dir| dir.join("cc"))
      .find(|cc| cc.is_file())
  })
}

/// One line of the probe: [name, size, alignment, field offsets].
fn line(row: &str) -> (&str, usize, usize, Vec<usize>) {
  let mut it = row.split(' ');
  let name = it.next().expect("the name");
  let size = it.next().expect("the size");
  let align = it.next().expect("the alignment");
  let off_li = it.next().expect("the offsets");
  let off_li = off_li
    .trim_start_matches('[')
    .trim_end_matches(']')
    .split(',')
    .filter(|off| !off.is_empty())
    .map(|off| off.parse().expect("an offset"))
    .collect();
  (
    name,
    size.parse().expect("a size"),
    align.parse().expect("an alignment"),
    off_li,
  )
}

#[test]
fn another_major_or_a_short_struct_is_refused() {
  let size = size_of::<Host>();
  assert_eq!(abi_check(ABI_VERSION, size as u32, size), OK);
  // A minor version differs in what was appended, the bytes there decide.
  assert_eq!(abi_check(ABI_VERSION + 1, size as u32, size), OK);
  assert_eq!(
    abi_check(ABI_VERSION + 0x1_0000, size as u32, size),
    ERR_ABI
  );
  assert_eq!(abi_check(ABI_VERSION, size as u32 - 1, size), ERR_ABI);
  assert_eq!(abi_major(ABI_VERSION), 1);
  assert_eq!(
    field_end::<AddObj>(offset_of!(Host, add_obj)),
    size_of::<Host>()
  );
}

#[test]
fn the_tables_carry_what_the_other_side_needs() {
  let full = host(ABI_VERSION, size_of::<Host>() as u32);
  assert_eq!(host_check(&full), OK);
  // A host from before the resource types: no `add_obj` in its table.
  let old = Host {
    struct_size: offset_of!(Host, add_obj) as u32,
    ..full
  };
  assert_eq!(host_check(&old), ERR_ABI);
  assert_eq!(
    host_check(&Host {
      add_obj: None,
      ..full
    }),
    ERR_ARG
  );
  assert_eq!(
    host_check(&Host {
      add_fn: None,
      ..full
    }),
    ERR_ARG
  );
  assert_eq!(
    host_check(&host(ABI_VERSION + 0x1_0000, size_of::<Host>() as u32)),
    ERR_ABI
  );

  let full = Plugin {
    abi_version: ABI_VERSION,
    struct_size: size_of::<Plugin>() as u32,
    plugin_name: c"cdemo".as_ptr(),
    register_fn: Some(register),
    context_created: None,
    context_destroyed: None,
  };
  assert_eq!(plugin_check(&full), OK);
  assert_eq!(
    plugin_check(&Plugin {
      register_fn: None,
      ..full
    }),
    ERR_ARG
  );
  assert_eq!(
    plugin_check(&Plugin {
      plugin_name: c"".as_ptr(),
      ..full
    }),
    ERR_ARG
  );
  assert_eq!(
    plugin_check(&Plugin {
      plugin_name: null(),
      ..full
    }),
    ERR_ARG
  );
  assert_eq!(
    plugin_check(&Plugin {
      abi_version: ABI_VERSION - 0x1_0000,
      ..full
    }),
    ERR_ABI
  );
  // A plugin from before `register_fn`: its table ends at the name.
  let old = Plugin {
    struct_size: offset_of!(Plugin, register_fn) as u32,
    register_fn: None,
    ..full
  };
  assert_eq!(plugin_check(&old), ERR_ABI);
}

#[test]
fn the_header_is_c99_and_its_constants_agree() {
  let Some(clang) = clang() else {
    eprintln!("skip: no C compiler");
    return;
  };
  // The header alone: as C99, then as the C++ of the host.
  run(
    &clang,
    &arg_li("-std=c99", &["-fsyntax-only", "-x", "c", HEADER]),
  );
  run(
    &clang,
    &arg_li("-std=c++20", &["-fsyntax-only", "-x", "c++", HEADER]),
  );
  // What the compiler makes of the constants, in the order of CONST_LI.
  let dir = tmp("c99");
  let probe = dir.join("probe");
  run(
    &clang,
    &arg_li("-std=c99", &["-I", INCLUDE, "-o", arg(&probe), PROBE_C]),
  );
  let got_li: Vec<usize> = run(&probe, &[])
    .split_whitespace()
    .map(|n| n.parse().expect("a number"))
    .collect();
  let need_li = [
    ABI_VERSION as usize,
    abi_major(ABI_VERSION) as usize,
    (ABI_VERSION & 0xffff) as usize,
    field_end::<AddObj>(offset_of!(Host, add_obj)),
    field_end::<Release>(offset_of!(Plugin, context_destroyed)),
    field_end::<Entry>(offset_of!(FnDesc, entry)),
    field_end::<DropFn>(offset_of!(ObjDesc, drop)),
  ]
  .into_iter()
  .chain(CONST_LI.iter().map(|(_, value)| *value as usize))
  .collect::<Vec<usize>>();
  assert_eq!(got_li, need_li);
}

#[test]
fn bindgen_agrees_with_the_declarations() {
  if !Path::new(LIBCLANG_DIR).exists() {
    eprintln!("skip: the source tree is not synced");
    return;
  }
  // bindgen finds libclang through the environment: the work runs in a child
  // that carries the variable, this process keeps its own.
  if env::var_os(CHILD).is_none() {
    let exe = env::current_exe().expect("the test binary");
    let out = Command::new(exe)
      .env(CHILD, "1")
      .env("LIBCLANG_PATH", LIBCLANG_DIR)
      .args(["--exact", SELF, "--nocapture"])
      .output()
      .expect("the child runs");
    let (ok_text, err_text) = (
      String::from_utf8_lossy(&out.stdout),
      String::from_utf8_lossy(&out.stderr),
    );
    assert!(out.status.success(), "{ok_text}\n{err_text}");
    // A name the harness does not know runs no test at all, and passes.
    assert!(
      ok_text.contains("running 1 test") && ok_text.contains("1 passed"),
      "the child did not run {SELF}:\n{ok_text}\n{err_text}"
    );
    return;
  }
  let binding = Builder::default()
    .header(HEADER)
    .allowlist_type("web0_pl_.*")
    .allowlist_var("WEB0_PL_.*")
    .layout_tests(false)
    .derive_debug(false)
    .generate()
    .expect("bindgen reads the header")
    .to_string();
  let dir = tmp("bindgen");
  let src = dir.join("probe.rs");
  let bin = dir.join("probe");
  // The probe of bindgen sees neither the prelude of this build nor the
  // macros of the harness: it carries its own imports.
  fs::write(
    &src,
    format!(
      "use std::mem::{{align_of, offset_of, size_of}};\n{}\nfn main() {{\n{}\n}}",
      binding,
      type_li!(probe)
    ),
  )
  .expect("the probe source");
  run(
    Path::new("rustc"),
    &["--edition", "2021", "-o", arg(&bin), arg(&src)],
  );
  // A line of the layout starts with the type, one of a constant with an
  // upper case name.
  let probe_text = run(&bin, &[]);
  let (const_li, layout_li): (Vec<&str>, Vec<&str>) =
    probe_text.lines().partition(|row| row.starts_with("WEB0_"));
  assert_eq!(
    type_li!(mine),
    layout_li.iter().map(|row| line(row)).collect::<Vec<_>>()
  );
  assert_eq!(
    CONST_LI
      .iter()
      .map(|(name, value)| format!("{name}={value}"))
      .collect::<Vec<_>>(),
    const_li
  );
}

#[cfg(not(target_os = "windows"))]
type Main = unsafe extern "C" fn(*const Host, *mut Plugin) -> Status;

#[cfg(not(target_os = "windows"))]
#[test]
fn a_c_plugin_runs_the_protocol() {
  let Some(clang) = clang() else {
    eprintln!("skip: no C compiler");
    return;
  };
  let dir = tmp("plugin");
  let path = dir.join("libcdemo.so");
  run(
    &clang,
    &arg_li(
      "-std=c99",
      &[
        "-fPIC",
        "-shared",
        "-I",
        INCLUDE,
        "-o",
        arg(&path),
        PLUGIN_C,
      ],
    ),
  );
  // SAFETY: the library was built from tests/c/plugin.c a moment ago.
  let lib = unsafe { Library::new(&path) }.expect("the plugin loads");
  // SAFETY: `web0_plugin_main` is the one export of a plugin.
  let main = unsafe { lib.get::<Main>(b"web0_plugin_main\0") }.expect("the one export");

  // SAFETY: the plugin is tests/c/plugin.c. It reads the tables handed to
  // it and the slots of the call, and writes what they say it may.
  unsafe {
    // The full tables of both sides.
    let full = host(ABI_VERSION, size_of::<Host>() as u32);
    let mut plugin = out(size_of::<Plugin>() as u32);
    assert_eq!(main(&full, &mut plugin), OK);
    assert_eq!(plugin.abi_version, ABI_VERSION);
    assert_eq!(plugin.struct_size as usize, size_of::<Plugin>());
    assert_eq!(text(plugin.plugin_name), "cdemo");
    assert_eq!(plugin_check(&plugin), OK);

    // Registration hands a function and a resource type to the host.
    FN.set(0);
    OBJ.set(0);
    assert_eq!(plugin.register_fn.expect("the plugin registers")(&full), OK);
    let (desc, obj) = (
      &*(FN.get() as *const FnDesc),
      &*(OBJ.get() as *const ObjDesc),
    );
    assert_eq!(
      (
        text(desc.name),
        desc.argc,
        desc.ret_tag,
        text(obj.type_name),
        obj.drop
      ),
      ("add", 2, TAG_U32, "point", None)
    );
    assert_eq!(
      (*desc.arg_tag_li, *desc.arg_tag_li.add(1)),
      (TAG_U32, TAG_U32)
    );
    // The type id came through as the address of a static of the plugin.
    assert_eq!(obj.type_id, desc.arg_tag_li.cast::<c_void>());
    // The entry adds, with no host call in between.
    let slot_li = [slot_u32(2), slot_u32(40)];
    let mut ret = Slot {
      tag: TAG_NONE,
      u: SlotU { i64: 0 },
    };
    assert_eq!(
      desc.entry.expect("the slow entry")(null_mut(), slot_li.as_ptr(), 2, &mut ret),
      OK
    );
    assert_eq!((ret.tag, ret.u.u32), (TAG_U32, 42));

    // The life of a context.
    assert_eq!(plugin.context_created.expect("created")(null_mut()), OK);
    plugin.context_destroyed.expect("destroyed")(null_mut());

    // Another major version of the host: refused, nothing is written.
    let mut old = out(0);
    assert_eq!(
      main(
        &host(ABI_VERSION + 0x1_0000, size_of::<Host>() as u32),
        &mut old
      ),
      ERR_ABI
    );
    // A host table from before the resource types.
    assert_eq!(
      main(
        &host(
          ABI_VERSION,
          field_end::<AddFn>(offset_of!(Host, add_fn)) as u32
        ),
        &mut old
      ),
      ERR_ABI
    );
    assert_eq!(old.abi_version, 0);

    // A host from before the context callbacks: the plugin fills what fits
    // and reports the length it filled.
    let size = offset_of!(Plugin, context_created) as u32;
    let mut short = out(size);
    assert_eq!(main(&full, &mut short), OK);
    assert_eq!(
      (
        short.abi_version,
        short.struct_size,
        text(short.plugin_name)
      ),
      (ABI_VERSION, size, "cdemo")
    );
    assert!(short.register_fn.is_some());
    assert!(short.context_created.is_none() && short.context_destroyed.is_none());

    // A host from before `register_fn`: the name arrives alone, and the host
    // refuses what it cannot use.
    let mut short = out(field_end::<*const c_char>(offset_of!(Plugin, plugin_name)) as u32);
    assert_eq!(main(&full, &mut short), OK);
    assert_eq!(plugin_check(&short), ERR_ABI);

    // Short of the name: refused as well.
    let mut short = out(size_of::<u32>() as u32 * 2);
    assert_eq!(main(&full, &mut short), ERR_ABI);
    assert_eq!(short.abi_version, 0);
  }
}
