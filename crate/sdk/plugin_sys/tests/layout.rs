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
  ABI_VERSION, AddFn, AddMethod, AddObj, ArrGet, ArrNew, ArrSet, Attach, Attached, BlockingDesc,
  BlockingRun, Borrow, Buf, BufAbort, BufAlloc, BufCommit, BufLive, BufLiveAliveFn, BufLiveFn,
  BufLiveReleaseFn, BufNew, BufPin, BufPinFn, BufUnpinFn, CALLER_HOST, CALLER_PAGE, CALLER_WORKER,
  Call, CallCancel, CallResult, CallTake, CallToken, Caller, CallerGet, CallerKind, ChannelCall,
  ChannelDesc, ChannelDrop, ChannelEmit, ChannelNew, ChannelRun, ClosureCall, ClosureDesc,
  ContextFn, CreateFn, DropFn, DropKeep, DropWeak, ERR_ABI, ERR_ARG, ERR_BORROW, ERR_CLOSED,
  ERR_KIND_CUSTOM, ERR_KIND_ERROR, ERR_KIND_RANGE, ERR_KIND_TYPE, ERR_NO_WINDOW, ERR_NOT_ALLOWED,
  ERR_STATE, ERR_UNSUPPORTED, EVENT_BLURRED, EVENT_CLOSE, EVENT_CLOSED, EVENT_FOCUSED,
  EVENT_HIDDEN, EVENT_MOVED, EVENT_READY, EVENT_RESIZED, EVENT_SHOWN, EVENT_TITLE,
  EVENT_UNRESPONSIVE, Entry, Env, ErrKind, Event, EventCb, EventKind, FastEntry, FastEnvOf, FnDesc,
  Future, FuturePoll, Handle, Host, Keep, Kept, KeyIntern, MAX_ARGS, MAX_EXTERNAL_BYTES,
  MODE_FRAMELESS, MODE_FULLSCREEN, MODE_NORMAL, MODE_PET, MODE_TOOL, MODE_TRANSPARENT, Mode, Nav,
  OK, ObjDesc, ObjGet, ObjNew, ObjSet, OwnNew, OwnTake, PENDING, Plugin, Rect, Register, Release,
  SHOW_FULLSCREEN, SHOW_MAXIMIZED, SHOW_MINIMIZED, SHOW_NORMAL, Show, Slot, SlotU, SpawnBlocking,
  Status, Str, TAG_BOOL, TAG_BUF, TAG_BUF_MUT, TAG_F64, TAG_FN, TAG_FUTURE, TAG_I32, TAG_I64,
  TAG_NONE, TAG_PTR, TAG_RES, TAG_STR, TAG_U32, TAG_U64, TAG_VALUE, THROW, Tag, ThrowError, Trust,
  UiPost, UiRun, UiTask, Value, ValueCall, Waker, WeakGet, WeakRef, WindowBoundsGet,
  WindowBoundsSet, WindowCap, WindowClose, WindowCreate, WindowDrag, WindowFocus, WindowHide,
  WindowIgnoreMouse, WindowMaximize, WindowMinimize, WindowMove, WindowOff, WindowOn,
  WindowOptions, WindowRestore, WindowSet, WindowShapeSet, WindowShow, WindowState, WindowTitleGet,
  WindowTitleSet, abi_check, abi_major, callback_check, field_end, host_check, plugin_check,
  window_check,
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

/// Every type of the header: its C name, the declaration of this crate and
/// its fields.
macro_rules! type_li {
  ($m:ident) => {
    $m! {
      ("web0_pl_status_t", Status, []),
      ("web0_pl_err_kind_t", ErrKind, []),
      ("web0_pl_tag_t", Tag, []),
      ("web0_pl_value_t", Value, []),
      ("web0_pl_env_t", *mut Env, []),
      ("web0_pl_str_t", Str, [data, len]),
      ("web0_pl_buf_t", Buf, [data, len]),
      ("web0_pl_slot_u", SlotU, [b, i32, u32, i64, u64, f64, ptr, buf, str, val, fut]),
      ("web0_pl_slot_t", Slot, [tag, u]),
      ("web0_pl_waker_t", Waker, [ctx, wake]),
      ("web0_pl_future_poll_t", FuturePoll, []),
      ("web0_pl_future_t", Future, [abi_version, struct_size, data, poll, drop]),
      ("web0_pl_fn_t", Entry, []),
      ("web0_pl_drop_t", DropFn, []),
      ("web0_pl_fn_desc_t", FnDesc, [abi_version, struct_size, name, arg_tag_li, argc, ret_tag, entry, arg_name_li, fast_entry]),
      ("web0_pl_obj_desc_t", ObjDesc, [abi_version, struct_size, type_id, type_name, drop]),
      ("web0_pl_handle_t", Handle, []),
      ("web0_pl_closure_call_t", ClosureCall, []),
      ("web0_pl_closure_desc_t", ClosureDesc, [abi_version, struct_size, data, call, drop]),
      ("web0_pl_blocking_run_t", BlockingRun, []),
      ("web0_pl_blocking_desc_t", BlockingDesc, [abi_version, struct_size, data, run, drop]),
      ("web0_pl_spawn_blocking_t", SpawnBlocking, []),
      ("web0_pl_value_call_t", ValueCall, []),
      ("web0_pl_channel_run_t", ChannelRun, []),
      ("web0_pl_channel_desc_t", ChannelDesc, [abi_version, struct_size, data, run, drop]),
      ("web0_pl_channel_new_t", ChannelNew, []),
      ("web0_pl_channel_call_t", ChannelCall, []),
      ("web0_pl_channel_emit_t", ChannelEmit, []),
      ("web0_pl_channel_drop_t", ChannelDrop, []),
      ("web0_pl_caller_kind_t", CallerKind, []),
      ("web0_pl_caller_t", Caller, [abi_version, struct_size, kind, window_id, context, token_hi, token_lo, origin]),
      ("web0_pl_rect_t", Rect, [x, y, width, height]),
      ("web0_pl_show_t", Show, []),
      ("web0_pl_window_state_t", WindowState, [bounds, show, on_top, focused]),
      ("web0_pl_call_t", Call, [abi_version, struct_size, waker]),
      ("web0_pl_call_token_t", CallToken, []),
      ("web0_pl_result_t", CallResult, [abi_version, struct_size, status, code, window_id, generation, cap, subscription, state, message]),
      ("web0_pl_trust_t", Trust, []),
      ("web0_pl_nav_t", Nav, []),
      ("web0_pl_mode_t", Mode, []),
      ("web0_pl_window_options_t", WindowOptions, [abi_version, struct_size, url, bounds, trust, nav, shape, shape_have, cap, mode, min_width, min_height, max_width, max_height, x, y, center, title, background, has_background, skip_taskbar, show, parent]),
      ("web0_pl_event_kind_t", EventKind, []),
      ("web0_pl_event_t", Event, [kind, window_id, generation, state]),
      ("web0_pl_event_cb_t", EventCb, []),
      ("web0_pl_ui_run_t", UiRun, []),
      ("web0_pl_ui_task_t", UiTask, [abi_version, struct_size, data, run, drop]),
      ("web0_pl_caller_get_t", CallerGet, []),
      ("web0_pl_window_cap_t", WindowCap, []),
      ("web0_pl_window_create_t", WindowCreate, []),
      ("web0_pl_window_close_t", WindowClose, []),
      ("web0_pl_window_show_t", WindowShow, []),
      ("web0_pl_window_hide_t", WindowHide, []),
      ("web0_pl_window_bounds_get_t", WindowBoundsGet, []),
      ("web0_pl_window_bounds_set_t", WindowBoundsSet, []),
      ("web0_pl_window_move_t", WindowMove, []),
      ("web0_pl_window_drag_t", WindowDrag, []),
      ("web0_pl_window_ignore_mouse_t", WindowIgnoreMouse, []),
      ("web0_pl_window_shape_set_t", WindowShapeSet, []),
      ("web0_pl_window_on_t", WindowOn, []),
      ("web0_pl_window_off_t", WindowOff, []),
      ("web0_pl_ui_post_t", UiPost, []),
      ("web0_pl_call_take_t", CallTake, []),
      ("web0_pl_call_cancel_t", CallCancel, []),
      ("web0_pl_window_title_get_t", WindowTitleGet, []),
      ("web0_pl_window_title_set_t", WindowTitleSet, []),
      ("web0_pl_window_focus_t", WindowFocus, []),
      ("web0_pl_window_minimize_t", WindowMinimize, []),
      ("web0_pl_window_maximize_t", WindowMaximize, []),
      ("web0_pl_window_restore_t", WindowRestore, []),
      ("web0_pl_window_set_t", WindowSet, []),
      ("web0_pl_add_fn_t", AddFn, []),
      ("web0_pl_add_obj_t", AddObj, []),
      ("web0_pl_add_method_t", AddMethod, []),
      ("web0_pl_key_intern_t", KeyIntern, []),
      ("web0_pl_obj_new_t", ObjNew, []),
      ("web0_pl_obj_get_t", ObjGet, []),
      ("web0_pl_obj_set_t", ObjSet, []),
      ("web0_pl_arr_new_t", ArrNew, []),
      ("web0_pl_arr_get_t", ArrGet, []),
      ("web0_pl_arr_set_t", ArrSet, []),
      ("web0_pl_throw_t", ThrowError, []),
      ("web0_pl_own_new_t", OwnNew, []),
      ("web0_pl_own_take_t", OwnTake, []),
      ("web0_pl_borrow_t", Borrow, []),
      ("web0_pl_attach_t", Attach, []),
      ("web0_pl_attached_t", Attached, []),
      ("web0_pl_keep_t", Keep, []),
      ("web0_pl_kept_t", Kept, []),
      ("web0_pl_drop_keep_t", DropKeep, []),
      ("web0_pl_weak_ref_t", WeakRef, []),
      ("web0_pl_weak_get_t", WeakGet, []),
      ("web0_pl_drop_weak_t", DropWeak, []),
      ("web0_pl_create_fn_t", CreateFn, []),
      ("web0_pl_buf_pin_t", BufPin, []),
      ("web0_pl_buf_alloc_t", BufAlloc, []),
      ("web0_pl_buf_commit_t", BufCommit, []),
      ("web0_pl_buf_abort_t", BufAbort, []),
      ("web0_pl_buf_new_t", BufNew, []),
      ("web0_pl_buf_pin_fn_t", BufPinFn, []),
      ("web0_pl_buf_unpin_fn_t", BufUnpinFn, []),
      ("web0_pl_buf_live_t", BufLive, []),
      ("web0_pl_buf_live_fn_t", BufLiveFn, []),
      ("web0_pl_buf_live_release_fn_t", BufLiveReleaseFn, []),
      ("web0_pl_buf_live_alive_fn_t", BufLiveAliveFn, []),
      ("web0_pl_register_t", Register, []),
      ("web0_pl_context_fn_t", ContextFn, []),
      ("web0_pl_release_fn_t", Release, []),
      ("web0_pl_host_t", Host, [abi_version, struct_size, add_fn, add_obj, key_intern, obj_new, obj_get, obj_set, arr_new, arr_get, arr_set, throw_error, own_new, own_take, borrow, attach, attached, keep, kept, drop_keep, weak_ref, weak_get, drop_weak, create_fn, buf_alloc, buf_commit, buf_abort, buf_new, buf_pin, buf_unpin, buf_live, buf_live_release, buf_live_alive, spawn_blocking, caller_get, window_cap, window_create, window_close, window_show, window_hide, window_bounds_get, window_bounds_set, window_move, window_drag, window_ignore_mouse, window_shape_set, window_on, window_off, ui_post, call_take, call_cancel, value_call, channel_new, channel_call, channel_emit, channel_drop, add_method, window_title_get, window_title_set, window_focus, window_minimize, window_maximize, window_restore, window_set, fast_env_of]),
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

unsafe extern "C" fn window_create(
  _env: *mut Env,
  _caller: *const Caller,
  _options: *const WindowOptions,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_close(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_show(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_hide(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_bounds_get(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_bounds_set(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _bounds: *const Rect,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_move(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _x: i32,
  _y: i32,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_drag(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_ignore_mouse(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _ignore: i32,
  _forward: i32,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_shape_set(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _shape: u32,
  _shape_have: u32,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_on(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _kind_mask: u32,
  _cb: Option<EventCb>,
  _data: *mut c_void,
  _drop: Option<DropFn>,
  _call: *const Call,
  _out_subscription: *mut u64,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_off(
  _env: *mut Env,
  _caller: *const Caller,
  _subscription: u64,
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

// The window operations of 1303: none of these runs, and each has the
// signature the layout of the table reads.
unsafe extern "C" fn window_title_get(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_title_set(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _title: Str,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_focus(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_minimize(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_maximize(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_restore(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
  unimplemented!()
}

unsafe extern "C" fn window_set(
  _env: *mut Env,
  _caller: *const Caller,
  _window_id: i64,
  _bounds: *const Rect,
  _title: *const Str,
  _shape: u32,
  _shape_have: u32,
  _call: *const Call,
  _out_token: *mut CallToken,
) -> Status {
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
    window_create: Some(window_create),
    window_close: Some(window_close),
    window_show: Some(window_show),
    window_hide: Some(window_hide),
    window_bounds_get: Some(window_bounds_get),
    window_bounds_set: Some(window_bounds_set),
    window_move: Some(window_move),
    window_drag: Some(window_drag),
    window_ignore_mouse: Some(window_ignore_mouse),
    window_shape_set: Some(window_shape_set),
    window_on: Some(window_on),
    window_off: Some(window_off),
    ui_post: Some(ui_post),
    call_take: Some(call_take),
    call_cancel: Some(call_cancel),
    value_call: Some(value_call),
    channel_new: Some(channel_new),
    channel_call: Some(channel_call),
    channel_emit: Some(channel_emit),
    channel_drop: Some(channel_drop),
    add_method: Some(add_method),
    window_title_get: Some(window_title_get),
    window_title_set: Some(window_title_set),
    window_focus: Some(window_focus),
    window_minimize: Some(window_minimize),
    window_maximize: Some(window_maximize),
    window_restore: Some(window_restore),
    window_set: Some(window_set),
    fast_env_of: Some(fast_env_of),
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
  // The pool of the async work ends before the window group: a plugin of 0306
  // needs the table through it, and no more.
  let pool_end = field_end::<SpawnBlocking>(offset_of!(Host, spawn_blocking));
  assert!(pool_end < size_of::<Host>());
  assert_eq!(offset_of!(Host, caller_get), pool_end);
  // The window group ends before the callbacks and the channels (0308).
  let window_end = field_end::<CallCancel>(offset_of!(Host, call_cancel));
  assert!(window_end < size_of::<Host>());
  assert_eq!(offset_of!(Host, value_call), window_end);
  // The callbacks and the channels end before the window operations of 1303,
  // and the fast call of 0307 closes the table.
  let callback_end = field_end::<AddMethod>(offset_of!(Host, add_method));
  assert!(callback_end < size_of::<Host>());
  assert_eq!(offset_of!(Host, window_title_get), callback_end);
  assert_eq!(
    field_end::<WindowSet>(offset_of!(Host, window_set)),
    offset_of!(Host, fast_env_of)
  );
  assert_eq!(
    field_end::<FastEnvOf>(offset_of!(Host, fast_env_of)),
    size_of::<Host>()
  );
}

#[test]
fn the_tables_carry_what_the_other_side_needs() {
  let full = host(ABI_VERSION, size_of::<Host>() as u32);
  assert_eq!(host_check(&full), OK);
  // A host from before the values and exceptions: no `key_intern` in it.
  let old = Host {
    struct_size: offset_of!(Host, key_intern) as u32,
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
    host_check(&Host {
      key_intern: None,
      ..full
    }),
    ERR_ARG
  );
  assert_eq!(
    host_check(&Host {
      throw_error: None,
      ..full
    }),
    ERR_ARG
  );
  assert_eq!(
    host_check(&Host {
      buf_pin: None,
      ..full
    }),
    ERR_ARG
  );
  // The table a plugin of the pool needs ends within the window group: one
  // byte short of the pool end is refused, and the bytes the window group
  // added do not count for it.
  let pool_end = field_end::<SpawnBlocking>(offset_of!(Host, spawn_blocking)) as u32;
  assert_eq!(
    host_check(&Host {
      struct_size: pool_end - 1,
      ..full
    }),
    ERR_ABI
  );
  assert_eq!(
    host_check(&host(ABI_VERSION + 0x1_0000, size_of::<Host>() as u32)),
    ERR_ABI
  );

  // The window group is a group of its own: a table that ends at the pool of
  // 0306 is one the window calls refuse, and the groups above it still work.
  let pool_end = field_end::<SpawnBlocking>(offset_of!(Host, spawn_blocking)) as u32;
  let short = Host {
    struct_size: pool_end,
    ..full
  };
  assert_eq!(host_check(&short), OK);
  assert_eq!(window_check(&short), ERR_ABI);
  // A full table whose window calls are not all there is refused as malformed.
  let full = Host {
    struct_size: size_of::<Host>() as u32,
    ..full
  };
  assert_eq!(window_check(&full), OK);
  assert_eq!(
    window_check(&Host {
      window_create: None,
      ..full
    }),
    ERR_ARG
  );
  assert_eq!(
    window_check(&Host {
      call_cancel: None,
      ..full
    }),
    ERR_ARG
  );

  // The callbacks and the channels are a third group: a table that ends at the
  // windows of 1302 answers ERR_ABI to each of them, and the groups above
  // still work. The window operations of 1303 are past it, so the window group
  // is not whole either.
  let window_end = field_end::<CallCancel>(offset_of!(Host, call_cancel)) as u32;
  let short = Host {
    struct_size: window_end,
    ..full
  };
  assert_eq!(host_check(&short), OK);
  assert_eq!(window_check(&short), ERR_ABI);
  assert_eq!(callback_check(&short), ERR_ABI);
  assert_eq!(callback_check(&full), OK);
  assert_eq!(
    callback_check(&Host {
      value_call: None,
      ..full
    }),
    ERR_ARG
  );
  assert_eq!(
    callback_check(&Host {
      add_method: None,
      ..full
    }),
    ERR_ARG
  );
  // A table that ends at the callbacks of 0308 is the host of 0x00010007: the
  // window group is not whole on it, and the operations of 1303 answer ERR_ABI.
  let callback_end = field_end::<AddMethod>(offset_of!(Host, add_method)) as u32;
  let mid = Host {
    struct_size: callback_end,
    ..full
  };
  assert_eq!(host_check(&mid), OK);
  assert_eq!(callback_check(&mid), OK);
  assert_eq!(window_check(&mid), ERR_ABI);
  assert_eq!(
    window_check(&Host {
      window_set: None,
      ..full
    }),
    ERR_ARG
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
    field_end::<*const *const c_char>(offset_of!(FnDesc, arg_name_li)),
    field_end::<ThrowError>(offset_of!(Host, throw_error)),
    field_end::<CreateFn>(offset_of!(Host, create_fn)),
    field_end::<BufUnpinFn>(offset_of!(Host, buf_unpin)),
    field_end::<BufLiveAliveFn>(offset_of!(Host, buf_live_alive)),
    field_end::<DropFn>(offset_of!(Future, drop)),
    field_end::<DropFn>(offset_of!(BlockingDesc, drop)),
    field_end::<SpawnBlocking>(offset_of!(Host, spawn_blocking)),
    field_end::<DropFn>(offset_of!(ClosureDesc, drop)),
    field_end::<CallerGet>(offset_of!(Host, caller_get)),
    field_end::<CallCancel>(offset_of!(Host, call_cancel)),
    field_end::<ValueCall>(offset_of!(Host, value_call)),
    field_end::<AddMethod>(offset_of!(Host, add_method)),
    field_end::<WindowTitleGet>(offset_of!(Host, window_title_get)),
    field_end::<WindowSet>(offset_of!(Host, window_set)),
    field_end::<FastEntry>(offset_of!(FnDesc, fast_entry)),
    field_end::<FastEnvOf>(offset_of!(Host, fast_env_of)),
    field_end::<DropFn>(offset_of!(ChannelDesc, drop)),
    field_end::<Str>(offset_of!(Caller, origin)),
    field_end::<WindowState>(offset_of!(CallResult, state)),
    field_end::<Str>(offset_of!(WindowOptions, url)),
    field_end::<Mode>(offset_of!(WindowOptions, mode)),
    field_end::<Str>(offset_of!(WindowOptions, title)),
    field_end::<i64>(offset_of!(WindowOptions, parent)),
    field_end::<UiRun>(offset_of!(UiTask, run)),
    field_end::<WindowState>(offset_of!(Event, state)),
  ]
  .into_iter()
  .chain(CONST_LI.iter().map(|(_, value)| *value as usize))
  .chain([MAX_EXTERNAL_BYTES])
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

    // A host from before `register_fn`: the plugin cannot register, so it
    // refuses the table instead of writing a field that is not there.
    let mut short = out(field_end::<*const c_char>(offset_of!(Plugin, plugin_name)) as u32);
    assert_eq!(main(&full, &mut short), ERR_ABI);
    assert_eq!(plugin_check(&short), ERR_ABI);
    assert_eq!(short.abi_version, 0);

    // Short of the name: refused as well.
    let mut short = out(size_of::<u32>() as u32 * 2);
    assert_eq!(main(&full, &mut short), ERR_ABI);
    assert_eq!(short.abi_version, 0);
  }
}
