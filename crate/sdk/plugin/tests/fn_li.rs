//! The registration by list: functions written in a module of their own, named
//! by `#[plugin(fn_li = [...])]`, and the constants the metadata carries.

use core::{
  ffi::{CStr, c_char, c_void},
  mem::size_of,
  ptr,
};
use std::sync::{Mutex, OnceLock};

use web0_plugin::raw::{self, Env, Host, Slot, SlotU};

mod math {
  /// Adds two numbers.
  #[web0_plugin::export]
  pub fn add(a: u32, b: u32) -> u32 {
    a + b
  }

  /// Takes one from another.
  #[web0_plugin::export]
  pub fn sub(a: u32, b: u32) -> u32 {
    a.wrapping_sub(b)
  }

  /// A constant the page may see.
  pub const MODE: u32 = 3;

  /// A counter the page may hold: a resource of the plugin.
  #[web0_plugin::resource]
  pub struct Counter;
}

#[web0_plugin::plugin(name = "math", fn_li = [math::add, math::sub], obj_li = [math::Counter], const_li = [math::MODE])]
mod api {}

fn registered() -> &'static Mutex<Vec<String>> {
  static NAMES: OnceLock<Mutex<Vec<String>>> = OnceLock::new();
  NAMES.get_or_init(Mutex::default)
}

unsafe extern "C" fn add_fn(_host: *const Host, desc: *const raw::FnDesc) -> raw::Status {
  let name = unsafe { CStr::from_ptr((*desc).name) };
  registered()
    .lock()
    .expect("the names")
    .push(name.to_string_lossy().into_owned());
  raw::OK
}

unsafe extern "C" fn add_obj(_host: *const Host, desc: *const raw::ObjDesc) -> raw::Status {
  let name = unsafe { CStr::from_ptr((*desc).type_name) };
  registered()
    .lock()
    .expect("the names")
    .push(name.to_string_lossy().into_owned());
  raw::OK
}

unsafe extern "C" fn key_intern(_env: *mut Env, _key: *const c_char, _len: usize) -> u32 {
  0
}

unsafe extern "C" fn obj_new(_env: *mut Env) -> raw::Value {
  0
}

unsafe extern "C" fn obj_get(
  _env: *mut Env,
  _obj: raw::Value,
  _key: u32,
  _tag: raw::Tag,
  _out: *mut Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn obj_set(
  _env: *mut Env,
  _obj: raw::Value,
  _key: u32,
  _value: *const Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn arr_new(_env: *mut Env, _len: u32) -> raw::Value {
  0
}

unsafe extern "C" fn arr_get(
  _env: *mut Env,
  _arr: raw::Value,
  _at: u32,
  _tag: raw::Tag,
  _out: *mut Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn arr_set(
  _env: *mut Env,
  _arr: raw::Value,
  _at: u32,
  _value: *const Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn own_new(
  _env: *mut Env,
  _type_id: *const c_void,
  _data: *mut c_void,
  _external_size: usize,
  _out: *mut Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn own_take(
  _env: *mut Env,
  _value: raw::Value,
  _type_id: *const c_void,
  _out: *mut *mut c_void,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn borrow(
  _env: *mut Env,
  _value: raw::Value,
  _type_id: *const c_void,
  _exclusive: i32,
  _out: *mut *mut c_void,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn attach(
  _env: *mut Env,
  _obj: raw::Value,
  _key: u32,
  _value: *const Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn attached(
  _env: *mut Env,
  _obj: raw::Value,
  _key: u32,
  _out: *mut Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn keep(_env: *mut Env, _value: *const Slot) -> raw::Handle {
  0
}

unsafe extern "C" fn kept(_env: *mut Env, _handle: raw::Handle, _out: *mut Slot) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn drop_keep(_env: *mut Env, _handle: raw::Handle) {}

unsafe extern "C" fn weak_ref(_env: *mut Env, _value: *const Slot) -> raw::Handle {
  0
}

unsafe extern "C" fn weak_get(
  _env: *mut Env,
  _handle: raw::Handle,
  _out: *mut Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn drop_weak(_env: *mut Env, _handle: raw::Handle) {}

unsafe extern "C" fn create_fn(
  _env: *mut Env,
  _desc: *const raw::ClosureDesc,
  _out: *mut Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn throw_error(
  _env: *mut Env,
  _kind: raw::ErrKind,
  _message: *const c_char,
  _message_len: usize,
  _class_name: *const c_char,
  _class_name_len: usize,
  _code: i32,
  _has_code: i32,
) {
}

unsafe extern "C" fn buf_alloc(
  _env: *mut Env,
  _len: usize,
  _data: *mut *mut u8,
  _token: *mut u64,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn buf_commit(
  _env: *mut Env,
  _token: u64,
  _len: usize,
  _out: *mut Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn buf_abort(_env: *mut Env, _token: u64) {}

unsafe extern "C" fn buf_new(
  _env: *mut Env,
  _data: *const u8,
  _len: usize,
  _out: *mut Slot,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn buf_pin(
  _env: *mut Env,
  _value: raw::Value,
  _data: *mut *const u8,
  _len: *mut usize,
  _pin: *mut raw::BufPin,
) -> raw::Status {
  raw::ERR_ARG
}

unsafe extern "C" fn buf_unpin(_env: *mut Env, _pin: raw::BufPin) {}

unsafe extern "C" fn buf_live(_env: *mut Env) -> *mut raw::BufLive {
  ptr::null_mut()
}

unsafe extern "C" fn buf_live_release(_live: *mut raw::BufLive) {}

unsafe extern "C" fn buf_live_alive(_live: *const raw::BufLive) -> i32 {
  0
}

unsafe extern "C" fn spawn_blocking(
  _env: *mut Env,
  _desc: *const raw::BlockingDesc,
) -> raw::Status {
  raw::ERR_ARG
}

/// The table of the host, once for the test binary.
fn install() -> &'static Host {
  static HOST: OnceLock<&'static Host> = OnceLock::new();
  HOST.get_or_init(|| {
    let host = Host {
      abi_version: raw::ABI_VERSION,
      struct_size: size_of::<Host>() as u32,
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
      // The tests of the list name no window: the group is the one of 1302.
      caller_get: None,
      window_cap: None,
      window_create: None,
      window_close: None,
      window_show: None,
      window_hide: None,
      window_bounds_get: None,
      window_bounds_set: None,
      window_move: None,
      window_drag: None,
      window_ignore_mouse: None,
      window_shape_set: None,
      window_on: None,
      window_off: None,
      ui_post: None,
      call_take: None,
      call_cancel: None,
      // The tests of the list name no function of the page and no method.
      value_call: None,
      channel_new: None,
      channel_call: None,
      channel_emit: None,
      channel_drop: None,
      add_method: None,
      // The tests of the list name no operation of 1303, and no fast call
      // of 0307, either.
      window_title_get: None,
      window_title_set: None,
      window_focus: None,
      window_minimize: None,
      window_maximize: None,
      window_restore: None,
      window_set: None,
      fast_env_of: None,
    };
    Box::leak(Box::new(host))
  })
}

#[test]
fn the_list_registers_the_functions_it_names() {
  let host = install();
  let mut plugin = raw::Plugin {
    abi_version: raw::ABI_VERSION,
    struct_size: size_of::<raw::Plugin>() as u32,
    plugin_name: ptr::null(),
    register_fn: None,
    context_created: None,
    context_destroyed: None,
  };
  // SAFETY: the table is the one of the test, and the table is local.
  assert_eq!(unsafe { web0_plugin_main(host, &mut plugin) }, raw::OK);
  let name = unsafe { CStr::from_ptr(plugin.plugin_name) };
  assert_eq!(name.to_str().expect("UTF-8"), "math");
  // SAFETY: the registration only hands the descriptors over.
  assert_eq!(
    unsafe { plugin.register_fn.expect("register")(host) },
    raw::OK
  );
  let names = registered().lock().expect("the names").clone();
  assert_eq!(names, ["add", "sub", "Counter"]);

  // The descriptor of a function of the list is the one `#[export]` made.
  let desc = &math::__WEB0_FN_ADD;
  let env = ptr::NonNull::<Env>::dangling().as_ptr();
  let arg_li = [
    Slot {
      tag: raw::TAG_U32,
      u: SlotU { u32: 2 },
    },
    Slot {
      tag: raw::TAG_U32,
      u: SlotU { u32: 40 },
    },
  ];
  let mut ret = Slot {
    tag: raw::TAG_NONE,
    u: SlotU { u64: 0 },
  };
  // SAFETY: the entry only reads the slots of the call.
  let status = unsafe { desc.entry.expect("the entry")(env, arg_li.as_ptr(), 2, &mut ret) };
  assert_eq!(status, raw::OK);
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 42));
}
