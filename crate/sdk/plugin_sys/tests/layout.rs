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
  mem::{offset_of, size_of, zeroed},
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
  ABI_VERSION, BlockingDesc, BufLive, BufPin, CALLER_HOST, CALLER_PAGE, CALLER_WORKER, Call,
  CallResult, CallToken, Caller, ChannelDesc, ClosureDesc, ERR_ABI, ERR_ARG, ERR_BORROW,
  ERR_CLOSED, ERR_KIND_CUSTOM, ERR_KIND_ERROR, ERR_KIND_RANGE, ERR_KIND_TYPE, ERR_NO_WINDOW,
  ERR_NOT_ALLOWED, ERR_STATE, ERR_UNSUPPORTED, EVENT_BLURRED, EVENT_CLOSE, EVENT_CLOSED,
  EVENT_FOCUSED, EVENT_HIDDEN, EVENT_MOVED, EVENT_READY, EVENT_RESIZED, EVENT_SHOWN, EVENT_TITLE,
  EVENT_UNRESPONSIVE, Env, ErrKind, FnDesc, Handle, Host, MAX_ARGS, MODE_FRAMELESS,
  MODE_FULLSCREEN, MODE_NORMAL, MODE_PET, MODE_TOOL, MODE_TRANSPARENT, OK, ObjDesc, PENDING,
  Plugin, SHOW_FULLSCREEN, SHOW_MAXIMIZED, SHOW_MINIMIZED, SHOW_NORMAL, Slot, SlotU, Status, Str,
  TAG_BOOL, TAG_BUF, TAG_BUF_MUT, TAG_F64, TAG_FN, TAG_FUTURE, TAG_I32, TAG_I64, TAG_NONE, TAG_PTR,
  TAG_RES, TAG_STR, TAG_U32, TAG_U64, TAG_VALUE, THROW, Tag, UiTask, Value, Waker, WindowOp,
  abi_check, host_check, plugin_check,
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
  ("WEB0_PL_ABI_VERSION", ABI_VERSION as Status),
  ("WEB0_PL_OK", OK),
  ("WEB0_PL_THROW", THROW),
  ("WEB0_PL_ERR_ABI", ERR_ABI),
  ("WEB0_PL_ERR_ARG", ERR_ARG),
  ("WEB0_PL_ERR_CLOSED", ERR_CLOSED),
  ("WEB0_PL_ERR_BORROW", ERR_BORROW),
  ("WEB0_PL_PENDING", PENDING),
  ("WEB0_PL_ERR_NOT_ALLOWED", ERR_NOT_ALLOWED),
  ("WEB0_PL_ERR_NO_WINDOW", ERR_NO_WINDOW),
  ("WEB0_PL_ERR_UNSUPPORTED", ERR_UNSUPPORTED),
  ("WEB0_PL_ERR_STATE", ERR_STATE),
  ("WEB0_PL_CALLER_HOST", CALLER_HOST),
  ("WEB0_PL_CALLER_PAGE", CALLER_PAGE),
  ("WEB0_PL_CALLER_WORKER", CALLER_WORKER),
  ("WEB0_PL_SHOW_NORMAL", SHOW_NORMAL),
  ("WEB0_PL_SHOW_MINIMIZED", SHOW_MINIMIZED),
  ("WEB0_PL_SHOW_MAXIMIZED", SHOW_MAXIMIZED),
  ("WEB0_PL_SHOW_FULLSCREEN", SHOW_FULLSCREEN),
  ("WEB0_PL_EVENT_MOVED", EVENT_MOVED),
  ("WEB0_PL_EVENT_RESIZED", EVENT_RESIZED),
  ("WEB0_PL_EVENT_FOCUSED", EVENT_FOCUSED),
  ("WEB0_PL_EVENT_BLURRED", EVENT_BLURRED),
  ("WEB0_PL_EVENT_CLOSED", EVENT_CLOSED),
  ("WEB0_PL_EVENT_SHOWN", EVENT_SHOWN),
  ("WEB0_PL_EVENT_HIDDEN", EVENT_HIDDEN),
  ("WEB0_PL_EVENT_READY", EVENT_READY),
  ("WEB0_PL_EVENT_CLOSE", EVENT_CLOSE),
  ("WEB0_PL_EVENT_TITLE", EVENT_TITLE),
  ("WEB0_PL_EVENT_UNRESPONSIVE", EVENT_UNRESPONSIVE),
  ("WEB0_PL_MODE_NORMAL", MODE_NORMAL),
  ("WEB0_PL_MODE_FRAMELESS", MODE_FRAMELESS),
  ("WEB0_PL_MODE_TRANSPARENT", MODE_TRANSPARENT),
  ("WEB0_PL_MODE_TOOL", MODE_TOOL),
  ("WEB0_PL_MODE_PET", MODE_PET),
  ("WEB0_PL_MODE_FULLSCREEN", MODE_FULLSCREEN),
  ("WEB0_PL_ERR_KIND_ERROR", ERR_KIND_ERROR),
  ("WEB0_PL_ERR_KIND_TYPE", ERR_KIND_TYPE),
  ("WEB0_PL_ERR_KIND_RANGE", ERR_KIND_RANGE),
  ("WEB0_PL_ERR_KIND_CUSTOM", ERR_KIND_CUSTOM),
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
  ("WEB0_PL_TAG_RES", TAG_RES),
  ("WEB0_PL_TAG_BUF_MUT", TAG_BUF_MUT),
  ("WEB0_PL_TAG_FN", TAG_FN),
  ("WEB0_PL_MAX_ARGS", MAX_ARGS as Status),
];

thread_local! {
  // Where the host put the last descriptor it took, as an address.
  static FN: Cell<usize> = const { Cell::new(0) };
  static OBJ: Cell<usize> = const { Cell::new(0) };
}

/// The structs of the header the host and the plugin exchange: each C name,
/// the declaration of this crate and its fields.
macro_rules! type_li {
  ($m:ident) => {
    $m! {
      ("web0_pl_host_t", Host, [abi_version, struct_size, add_fn, add_obj, key_intern, obj_new, obj_get, obj_set, arr_new, arr_get, arr_set, arr_get_batch, arr_set_batch, throw_error, own_new, own_take, borrow, attach, attached, keep, kept, drop_keep, weak_ref, weak_get, drop_weak, create_fn, buf_alloc, buf_commit, buf_abort, buf_new, buf_pin, buf_unpin, buf_live, buf_live_release, buf_live_alive, spawn_blocking, caller_get, window_cap, window_op, ui_post, call_take, call_cancel, value_call, channel_new, channel_call, channel_emit, channel_drop, add_method, fast_env_of, keep_alive_add, keep_alive_release]),
      ("web0_pl_window_op_t", WindowOp, [abi_version, struct_size, kind, window_id, u]),
      ("web0_pl_fn_desc_t", FnDesc, [abi_version, struct_size, name, arg_tag_li, argc, ret_tag, entry, arg_name_li, fast_entry]),
      ("web0_pl_result_t", CallResult, [abi_version, struct_size, status, code, window_id, generation, cap, subscription, state, message]),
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

/// What this crate declares: [C name, size, field offsets].
macro_rules! mine {
  ($(($c:literal, $rust:ty, [$($field:ident),*])),* $(,)?) => {
    vec![
      $((
        $c,
        size_of::<$rust>(),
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
         println!(\"{c} {{}} [{{}}]\", size_of::<{c}>(), \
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

unsafe extern "C" fn key_intern(_env: *mut Env, _key: *const c_char, _len: usize) -> u32 {
  0
}

unsafe extern "C" fn obj_new(_env: *mut Env) -> Value {
  0
}

unsafe extern "C" fn obj_get(
  _env: *mut Env,
  _obj: Value,
  _key: u32,
  _tag: Tag,
  _out: *mut Slot,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn obj_set(
  _env: *mut Env,
  _obj: Value,
  _key: u32,
  _value: *const Slot,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn arr_new(_env: *mut Env, _len: u32) -> Value {
  0
}

unsafe extern "C" fn arr_get(
  _env: *mut Env,
  _arr: Value,
  _at: u32,
  _tag: Tag,
  _out: *mut Slot,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn arr_set(_env: *mut Env, _arr: Value, _at: u32, _value: *const Slot) -> Status {
  ERR_ARG
}

unsafe extern "C" fn arr_get_batch(
  _env: *mut Env,
  _arr: Value,
  _at: u32,
  _tag: Tag,
  _out: *mut Slot,
  _len: u32,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn arr_set_batch(
  _env: *mut Env,
  _arr: Value,
  _at: u32,
  _value_li: *const Slot,
  _len: u32,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn throw_error(
  _env: *mut Env,
  _kind: ErrKind,
  _message: *const c_char,
  _message_len: usize,
  _class_name: *const c_char,
  _class_name_len: usize,
  _code: i32,
  _has_code: i32,
) {
}

unsafe extern "C" fn own_new(
  _env: *mut Env,
  _type_id: *const c_void,
  _data: *mut c_void,
  _external_size: usize,
  _out: *mut Slot,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn own_take(
  _env: *mut Env,
  _value: Value,
  _type_id: *const c_void,
  _out: *mut *mut c_void,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn borrow(
  _env: *mut Env,
  _value: Value,
  _type_id: *const c_void,
  _exclusive: i32,
  _out: *mut *mut c_void,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn attach(_env: *mut Env, _obj: Value, _key: u32, _value: *const Slot) -> Status {
  ERR_ARG
}

unsafe extern "C" fn attached(_env: *mut Env, _obj: Value, _key: u32, _out: *mut Slot) -> Status {
  ERR_ARG
}

unsafe extern "C" fn keep(_env: *mut Env, _value: *const Slot) -> Handle {
  0
}

unsafe extern "C" fn kept(_env: *mut Env, _handle: Handle, _out: *mut Slot) -> Status {
  ERR_ARG
}

unsafe extern "C" fn drop_keep(_env: *mut Env, _handle: Handle) {}

unsafe extern "C" fn weak_ref(_env: *mut Env, _value: *const Slot) -> Handle {
  0
}

unsafe extern "C" fn weak_get(_env: *mut Env, _handle: Handle, _out: *mut Slot) -> Status {
  ERR_ARG
}

unsafe extern "C" fn drop_weak(_env: *mut Env, _handle: Handle) {}

unsafe extern "C" fn create_fn(
  _env: *mut Env,
  _desc: *const ClosureDesc,
  _out: *mut Slot,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn buf_alloc(
  _env: *mut Env,
  _len: usize,
  _data: *mut *mut u8,
  _token: *mut u64,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn buf_commit(
  _env: *mut Env,
  _token: u64,
  _len: usize,
  _out: *mut Slot,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn buf_abort(_env: *mut Env, _token: u64) {}

unsafe extern "C" fn buf_new(
  _env: *mut Env,
  _data: *const u8,
  _len: usize,
  _out: *mut Slot,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn buf_pin(
  _env: *mut Env,
  _value: Value,
  _data: *mut *const u8,
  _len: *mut usize,
  _pin: *mut BufPin,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn buf_unpin(_env: *mut Env, _pin: BufPin) {}

unsafe extern "C" fn buf_live(_env: *mut Env) -> *mut BufLive {
  null_mut()
}

unsafe extern "C" fn buf_live_release(_live: *mut BufLive) {}

unsafe extern "C" fn buf_live_alive(_live: *const BufLive) -> i32 {
  0
}

unsafe extern "C" fn spawn_blocking(_env: *mut Env, _desc: *const BlockingDesc) -> Status {
  ERR_ARG
}

// The callbacks, the channels and the methods of the host of the tests: none of
// these runs, and each has the signature the layout of the table reads.
unsafe extern "C" fn value_call(
  _env: *mut Env,
  _fn_slot: *const Slot,
  _recv: *const Slot,
  _arg_li: *const Slot,
  _argc: u32,
  _ret_tag: Tag,
  _ret: *mut Slot,
  _thrown_message: *mut Str,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn channel_new(
  _env: *mut Env,
  _fn_slot: *const Slot,
  _out_id: *mut u64,
) -> Status {
  ERR_ARG
}

unsafe extern "C" fn channel_call(_id: u64, _desc: *const ChannelDesc, _waker: Waker) -> Status {
  ERR_ARG
}

unsafe extern "C" fn channel_emit(_id: u64, _desc: *const ChannelDesc) -> Status {
  ERR_ARG
}

unsafe extern "C" fn channel_drop(_id: u64) {}

unsafe extern "C" fn add_method(
  _host: *const Host,
  _type_id: *const c_void,
  _desc: *const FnDesc,
) -> Status {
  ERR_ARG
}

// The window group of the host of the tests: none of these runs, and each has
// the signature the layout of the table reads.
unsafe extern "C" fn caller_get(_env: *mut Env, _out: *mut Caller) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_cap(_env: *mut Env, _out: *mut u32) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_op(
  _env: *mut Env,
  _op: *const WindowOp,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn ui_post(
  _env: *mut Env,
  _caller: *const Caller,
  _task: *const UiTask,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn call_take(_env: *mut Env, _token: CallToken, _out: *mut CallResult) -> Status {
  unimplemented!()
}

unsafe extern "C" fn call_cancel(_env: *mut Env, _token: CallToken) {
  unimplemented!()
}

unsafe extern "C" fn register(_host: *const Host) -> Status {
  OK
}

// The fast call of the host of the tests (0307): no isolate of the tests is
// one of a context, so it answers none.
unsafe extern "C" fn fast_env_of(_isolate: *mut c_void) -> *mut Env {
  null_mut()
}

// The keep-alive of the host of the tests (2003): the table is only read here.
unsafe extern "C" fn keep_alive_add(_env: *mut Env) -> Status {
  OK
}

unsafe extern "C" fn keep_alive_release(_env: *mut Env) -> Status {
  OK
}

/// The table of the host as the tests hand it to a plugin.
const fn host(abi_version: u32, struct_size: u32) -> Host {
  Host {
    abi_version,
    struct_size,
    add_fn: Some(add_fn),
    add_obj: Some(add_obj),
    key_intern: Some(key_intern),
    obj_new: Some(obj_new),
    obj_get: Some(obj_get),
    obj_set: Some(obj_set),
    arr_new: Some(arr_new),
    arr_get: Some(arr_get),
    arr_set: Some(arr_set),
    arr_get_batch: Some(arr_get_batch),
    arr_set_batch: Some(arr_set_batch),
    throw_error: Some(throw_error),
    own_new: Some(own_new),
    own_take: Some(own_take),
    borrow: Some(borrow),
    attach: Some(attach),
    attached: Some(attached),
    keep: Some(keep),
    kept: Some(kept),
    drop_keep: Some(drop_keep),
    weak_ref: Some(weak_ref),
    weak_get: Some(weak_get),
    drop_weak: Some(drop_weak),
    create_fn: Some(create_fn),
    buf_alloc: Some(buf_alloc),
    buf_commit: Some(buf_commit),
    buf_abort: Some(buf_abort),
    buf_new: Some(buf_new),
    buf_pin: Some(buf_pin),
    buf_unpin: Some(buf_unpin),
    buf_live: Some(buf_live),
    buf_live_release: Some(buf_live_release),
    buf_live_alive: Some(buf_live_alive),
    spawn_blocking: Some(spawn_blocking),
    caller_get: Some(caller_get),
    window_cap: Some(window_cap),
    window_op: Some(window_op),
    ui_post: Some(ui_post),
    call_take: Some(call_take),
    call_cancel: Some(call_cancel),
    value_call: Some(value_call),
    channel_new: Some(channel_new),
    channel_call: Some(channel_call),
    channel_emit: Some(channel_emit),
    channel_drop: Some(channel_drop),
    add_method: Some(add_method),
    fast_env_of: Some(fast_env_of),
    keep_alive_add: Some(keep_alive_add),
    keep_alive_release: Some(keep_alive_release),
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

/// One line of the probe: [name, size, field offsets].
fn line(row: &str) -> (&str, usize, Vec<usize>) {
  let mut it = row.split(' ');
  let name = it.next().expect("the name");
  let size = it.next().expect("the size");
  let off_li = it.next().expect("the offsets");
  let off_li = off_li
    .trim_start_matches('[')
    .trim_end_matches(']')
    .split(',')
    .filter(|off| !off.is_empty())
    .map(|off| off.parse().expect("an offset"))
    .collect();
  (name, size.parse().expect("a size"), off_li)
}

#[test]
fn another_version_or_another_length_is_refused() {
  let size = size_of::<Host>() as u32;
  assert_eq!(abi_check::<Host>(ABI_VERSION, size), OK);
  // The version and the length must both be the ones of this ABI: another
  // value of either is no table to talk to.
  assert_eq!(abi_check::<Host>(ABI_VERSION + 1, size), ERR_ABI);
  assert_eq!(abi_check::<Host>(ABI_VERSION + 0x1_0000, size), ERR_ABI);
  assert_eq!(abi_check::<Host>(ABI_VERSION, size - 1), ERR_ABI);
  assert_eq!(abi_check::<Host>(ABI_VERSION, size + 1), ERR_ABI);
}

#[test]
fn the_tables_carry_what_the_other_side_needs() {
  let full = host(ABI_VERSION, size_of::<Host>() as u32);
  assert_eq!(host_check(&full), OK);
  // Every entry of the table is there, and a hole in it is malformed.
  for hole in [
    Host {
      add_fn: None,
      ..full
    },
    Host {
      add_obj: None,
      ..full
    },
    Host {
      key_intern: None,
      ..full
    },
    Host {
      throw_error: None,
      ..full
    },
    Host {
      buf_pin: None,
      ..full
    },
    Host {
      window_op: None,
      ..full
    },
    Host {
      call_cancel: None,
      ..full
    },
    Host {
      value_call: None,
      ..full
    },
    Host {
      add_method: None,
      ..full
    },
    Host {
      fast_env_of: None,
      ..full
    },
    Host {
      keep_alive_add: None,
      ..full
    },
    Host {
      keep_alive_release: None,
      ..full
    },
  ] {
    assert_eq!(host_check(&hole), ERR_ARG);
  }
  // The length and the version are the ones of this ABI.
  assert_eq!(
    host_check(&host(ABI_VERSION + 0x1_0000, size_of::<Host>() as u32)),
    ERR_ABI
  );
  assert_eq!(
    host_check(&host(ABI_VERSION, size_of::<Host>() as u32 - 1)),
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
      struct_size: size_of::<Plugin>() as u32 - 1,
      ..full
    }),
    ERR_ABI
  );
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
  // The layout of the structs and the values of the constants, as the C
  // compiler and this crate declare them.
  let dir = tmp("c99");
  let probe = dir.join("probe");
  run(
    &clang,
    &arg_li("-std=c99", &["-I", INCLUDE, "-o", arg(&probe), PROBE_C]),
  );
  let probe_text = run(&probe, &[]);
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
      "use std::mem::{{offset_of, size_of}};\n{}\nfn main() {{\n{}\n}}",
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
    // The plugin of C names no fast entry: the tail of the descriptor is null.
    assert!(desc.fast_entry.is_null());
    // The names of the arguments came through, for the message of an error.
    assert_eq!(
      (text(*desc.arg_name_li), text(*desc.arg_name_li.add(1))),
      ("lhs", "rhs")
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

    // Another version of the host, and another length: refused, nothing is
    // written.
    let mut old = out(size_of::<Plugin>() as u32);
    assert_eq!(
      main(
        &host(ABI_VERSION + 0x1_0000, size_of::<Host>() as u32),
        &mut old
      ),
      ERR_ABI
    );
    assert_eq!(old.abi_version, 0);
    assert_eq!(
      main(&host(ABI_VERSION, size_of::<Host>() as u32 - 1), &mut old),
      ERR_ABI
    );
    assert_eq!(old.abi_version, 0);

    // The plugin answers the table the host allocated: another length is an
    // ABI it cannot fill.
    let mut short = out(size_of::<Plugin>() as u32 - 1);
    assert_eq!(main(&full, &mut short), ERR_ABI);
    assert_eq!(short.abi_version, 0);
  }
}
