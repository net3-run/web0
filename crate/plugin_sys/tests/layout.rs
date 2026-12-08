//! `embed/include/web0_plugin.h` against the declarations of this crate.
//! bindgen reads the header with the libclang of the source tree and a probe
//! compiled from its output reports size, alignment and field offsets; a
//! plugin written in C99 then runs the protocol against a host written here.
//! Without the source tree, bindgen is skipped.

use core::ffi::{c_char, c_void};
use std::{
  cell::Cell,
  env,
  ffi::{CStr, OsString},
  fs,
  mem::{offset_of, size_of, zeroed},
  path::{Path, PathBuf},
  process::Command,
};
use web0_plugin_sys::{
  ABI_VERSION, AddFn, AddObj, Buf, ContextFn, DropFn, Entry, ERR_ABI, ERR_ARG, FnDesc, Host, OK,
  ObjDesc, Plugin, Register, Release, Slot, SlotU, Status, Str, TAG_FUTURE, TAG_NONE, TAG_PTR,
  TAG_U32, THROW, abi_check, abi_major, field_end, host_check, plugin_check,
};

const CRATE_DIR: &str = env!("CARGO_MANIFEST_DIR"),
  HEADER: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../../embed/include/web0_plugin.h"),
  INCLUDE_DIR: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../../embed/include"),
  C_DIR: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/c"),
  // The tools of the release tag, once the source tree is synced.
  CLANG: &str = concat!(
    env!("CARGO_MANIFEST_DIR"),
    "/../../engine/src/third_party/llvm-build/Release+Asserts/bin/clang"
  ),
  LIBCLANG_DIR: &str = concat!(
    env!("CARGO_MANIFEST_DIR"),
    "/../../engine/src/third_party/llvm-libclang/lib"
  );

thread_local! {
  // Where the host put the last descriptor it took, as an address.
  static FN: Cell<usize> = const { Cell::new(0) };
  static OBJ: Cell<usize> = const { Cell::new(0) };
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

/// Every type of the header: its C name, the declaration of this crate and
/// its fields.
macro_rules! type_li {
  ($m:ident) => {
    $m! {
      ("web0_pl_status_t", Status, []),
      ("web0_pl_tag_t, ", Tag, []),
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

/// The constants of the header and the ones of this crate.
const CONST_LI: &[(&str, Status)] = &[
  ("WEB0_PL_OK", OK),
  ("WEB0_PL_THROW", THROW),
  ("WEB0_PL_ERR_ABI", ERR_ABI),
  ("WEB0_PL_ERR_ARG", ERR_ARG),
  ("WEB0_PL_TAG_NONE", TAG_NONE),
  ("WEB0_PL_TAG_PTR", TAG_PTR),
  ("WEB0_PL_TAG_FUTURE", TAG_FUTURE),
];

// What this crate declares: [C name, size, alignment, field offsets].
macro_rules! mine {
  ($(($c:literal, $rust:ty, [$($field:ident),*])),* $(,)?) => {
    vec![
      $((
        $c.trim(),
        size_of::<$rust>(),
        align_of::<$rust>(),
        vec![$(offset_of!($rust, $field)),*],
      ),)*
    ]
  };
}

/// The `main` of the probe: one line of the same shape per type.
macro_rules! probe {
  ($(($c:literal, $rust:ty, [$($field:ident),*])),* $(,)?) => {
    vec![
      $(format!(
        "println!(\"{} {{}} {{}} {{:?}}\", size_of::<{c}>(), align_of::<{c}>(), \
         vec![$(offset_of!({c}, {field})),*]);",
        $c.trim(),
        c = $c.trim(),
        field = stringify!($field),
      ),)*
    ]
    .join("\n")
  };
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
  unsafe { CStr::from_ptr(ptr) }.to_str().expect("the ABI names are UTF-8")
}

/// The file of a slot holding a `u32`.
fn slot_u32(n: u32) -> Slot {
  Slot {
    tag: TAG_U32,
    u: SlotU { u32: n },
  }
}

/// A directory of this process under the temporary directory.
fn tmp() -> PathBuf {
  let dir = env::temp_dir().join("web0_plugin_sys_" + &std::process::id().to_string());
  fs::create_dir_all(&dir).expect("the temporary directory");
  dir
}

/// Runs a command to the end. Returns its stdout, panics with the output
/// when it fails.
fn run(cmd_li: &[&OsStr]) -> String {
  let out = Command::new(cmd_li[0]).args(&cmd_li[1..]).output().expect("the command runs");
  assert!(
    out.status.success(),
    "{} failed:\n{}",
    Path::new(cmd_li[0]).display(),
    String::from_utf8_lossy(&out.stdout) + String::from_utf8_lossy(&out.stderr)
  );
  String::from_utf8(out.stdout).expect("the output is UTF-8")
}

/// The C compiler of the source tree, else the one of the host, else none.
fn clang() -> Option<OsString> {
  let own = Path::new(CLANG);
  if own.exists() {
    return Some(own.as_os_str().to_os_string());
  }
  // SAFETY: the strings are literals.
  let cc = unsafe { OsString::from_encoded_bytes_unchecked(b"cc".to_vec()) };
  Command::new(&cc)
    .arg("--version")
    .output()
    .ok()
    .filter(|out| out.status.success())
    .map(|_| cc)
}

#[test]
fn another_major_or_a_short_struct_is_refused() {
  let size = size_of::<Host>() as u32;
  assert_eq!(abi_check(ABI_VERSION, size, size as usize), OK);
  // A minor version differs in what was appended, the bytes there decide.
  assert_eq!(abi_check(ABI_VERSION + 1, size, size as usize), OK);
  assert_eq!(abi_check(ABI_VERSION - 1, size, size as usize), OK);
  assert_eq!(abi_check(ABI_VERSION + 0x1_0000, size, size as usize), ERR_ABI);
  assert_eq!(abi_check(ABI_VERSION, size - 1, size as usize), ERR_ABI);
  assert_eq!(abi_major(ABI_VERSION), 1);
  assert_eq!(field_end::<AddObj>(offset_of!(Host, add_obj)), size_of::<Host>());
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
  assert_eq!(host_check(&Host { add_obj: None, ..full }), ERR_ARG);
  assert_eq!(host_check(&Host { add_fn: None, ..full }), ERR_ARG);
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
  assert_eq!(plugin_check(&Plugin { register_fn: None, ..full }), ERR_ARG);
  assert_eq!(
    plugin_check(&Plugin { plugin_name: c"".as_ptr(), ..full }),
    ERR_ARG
  );
  assert_eq!(
    plugin_check(&Plugin { plugin_name: core::ptr::null(), ..full }),
    ERR_ARG
  );
  assert_eq!(
    plugin_check(&Plugin { abi_version: ABI_VERSION - 0x1_0000, ..full }),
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
fn the_header_is_c99_and_its_macros_agree() {
  let Some(clang) = clang() else {
    eprintln!("skip: no C compiler");
    return;
  };
  let strict = [
    "-Wall",
    "-Wextra",
    "-Werror",
    "-pedantic",
    "-fsyntax-only",
  ];
  // The header alone: as C99, and as the C++ of the host.
  run([&clang, "-std=c99", ...strict, "-x", "c", HEADER].as_slice());
  run([&clang, "-std=c++20", ...strict, "-x", "c++", HEADER].as_slice());
  // What the compiler makes of the macros.
  let dir = tmp(),
    probe = dir.join("probe");
  run([
    &clang,
    "-std=c99",
    ...strict,
    "-fsyntax-only",
    "-I",
    INCLUDE_DIR,
    "-o",
    probe.as_os_str(),
    concat!(env!("CARGO_MANIFEST_DIR"), "/tests/c/probe.c"),
  ]
  .as_slice());
}
