//! Raw C ABI declarations of the web0 plugin interface. Each type is a
//! `web0_pl_*` of `embed/include/web0_plugin.h`, field by field, and grows
//! under the same rules: another major version refuses the other side, a
//! field is read once the struct of the other side is long enough to hold
//! it. The safe layer over it is `web0_plugin`.

use core::{
  ffi::{c_char, c_void},
  marker::{PhantomData, PhantomPinned},
  mem::{offset_of, size_of},
};

/// The ABI this crate was built against: the major version sits in the high
/// half, the minor one in the low half.
pub const ABI_VERSION: u32 = 0x0001_0000;

/// The result of a call across the boundary.
pub type Status = i32;

/// The call succeeded.
pub const OK: Status = 0;
/// The plugin threw, the exception hangs on the env.
pub const THROW: Status = 1;
/// The other side runs another ABI: another major version, or a struct too
/// short for a field this side needs.
pub const ERR_ABI: Status = 2;
/// An argument of the call is malformed.
pub const ERR_ARG: Status = 3;

/// The kind of payload a slot holds.
pub type Tag = i32;

/// An empty slot, what a zeroed slot is.
pub const TAG_NONE: Tag = 0;
pub const TAG_BOOL: Tag = 1;
pub const TAG_I32: Tag = 2;
pub const TAG_U32: Tag = 3;
pub const TAG_I64: Tag = 4;
pub const TAG_U64: Tag = 5;
pub const TAG_F64: Tag = 6;
/// A pointer, an opaque resource among them.
pub const TAG_PTR: Tag = 7;
/// Bytes to read.
pub const TAG_BUF: Tag = 8;
/// UTF-8.
pub const TAG_STR: Tag = 9;
pub const TAG_VALUE: Tag = 10;
/// A pointer to a future.
pub const TAG_FUTURE: Tag = 11;

/// A JS context on its own thread, owned by the host.
#[repr(C)]
pub struct Env {
  _data: [u8; 0],
  _marker: PhantomData<(*mut u8, PhantomPinned)>,
}

/// A future a plugin hands to the host.
#[repr(C)]
pub struct Future {
  _data: [u8; 0],
  _marker: PhantomData<(*mut u8, PhantomPinned)>,
}

/// A V8 local handle as one machine word, 0 is an empty handle.
pub type Value = usize;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Str {
  pub data: *const c_char,
  pub len: usize,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Buf {
  pub data: *const u8,
  pub len: usize,
}

/// One argument or one return value. The tag says which member holds it.
#[repr(C)]
#[derive(Clone, Copy)]
pub union SlotU {
  pub b: i32,
  pub i32: i32,
  pub u32: u32,
  pub i64: i64,
  pub u64: u64,
  pub f64: f64,
  pub ptr: *mut c_void,
  pub buf: Buf,
  pub str: Str,
  pub val: Value,
  pub fut: *mut Future,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Slot {
  pub tag: Tag,
  pub u: SlotU,
}

/// The one entry of a plugin function: it reads `argc` argument slots, writes
/// the return value into `ret` and returns the status. No host call sits in
/// between.
pub type Entry =
  unsafe extern "C" fn(env: *mut Env, args: *const Slot, argc: u32, ret: *mut Slot) -> Status;

/// Frees a resource of a type.
pub type DropFn = unsafe extern "C" fn(obj: *mut c_void);

#[repr(C)]
#[derive(Clone, Copy)]
pub struct FnDesc {
  pub abi_version: u32,
  pub struct_size: u32,
  /// The name the page imports from the module of the plugin.
  pub name: *const c_char,
  /// `argc` tags, one per parameter.
  pub arg_tag_li: *const Tag,
  pub argc: u32,
  pub ret_tag: Tag,
  /// The slow entry, a fast one is appended when a signature allows one.
  pub entry: Option<Entry>,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ObjDesc {
  pub abi_version: u32,
  pub struct_size: u32,
  /// The address of a static of the type's owner, unique in the process.
  pub type_id: *const c_void,
  pub type_name: *const c_char,
  /// `None` for a type that holds nothing to free.
  pub drop: Option<DropFn>,
}

/// Registration: the host takes one function descriptor.
pub type AddFn = unsafe extern "C" fn(host: *const Host, desc: *const FnDesc) -> Status;
/// Registration: the host takes one resource type descriptor.
pub type AddObj = unsafe extern "C" fn(host: *const Host, desc: *const ObjDesc) -> Status;
/// Hands the functions and the resource types of a plugin to the host.
pub type Register = unsafe extern "C" fn(host: *const Host) -> Status;
/// A JS context came up on its own thread.
pub type ContextFn = unsafe extern "C" fn(env: *mut Env) -> Status;
/// A JS context is going away on its own thread.
pub type Release = unsafe extern "C" fn(env: *mut Env);

/// What the host offers. The groups are appended card by card.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Host {
  pub abi_version: u32,
  pub struct_size: u32,
  /// Called from `register_fn` of a plugin, once per process.
  pub add_fn: Option<AddFn>,
  pub add_obj: Option<AddObj>,
}

/// What a plugin is. The host zeroes the struct and writes into
/// `struct_size` the bytes it allocated.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Plugin {
  /// The ABI the plugin was built against.
  pub abi_version: u32,
  /// In: the bytes the host allocated. Out: the bytes the plugin filled.
  pub struct_size: u32,
  /// UTF-8 and not empty, the name of the module `web0:<plugin_name>`.
  pub plugin_name: *const c_char,
  /// Once per process, after `web0_plugin_main`.
  pub register_fn: Option<Register>,
  pub context_created: Option<ContextFn>,
  pub context_destroyed: Option<Release>,
}

/// The end of a field that starts at `start`: the length a struct needs to
/// hold it.
pub const fn field_end<T>(start: usize) -> usize {
  start + size_of::<T>()
}

/// The major version of an `abi_version`.
pub const fn abi_major(version: u32) -> u32 {
  version >> 16
}

/// [OK] when a struct of the other side was built against the same major
/// version and its `size` holds every byte up to `need_end`, else [ERR_ABI].
pub const fn abi_check(version: u32, size: u32, need_end: usize) -> Status {
  if abi_major(version) != abi_major(ABI_VERSION) || (size as usize) < need_end {
    return ERR_ABI;
  }
  OK
}

/// [OK] when the table of the host carries what a plugin needs to register,
/// [ERR_ARG] when an entry of it is missing.
pub fn host_check(host: &Host) -> Status {
  let status = abi_check(
    host.abi_version,
    host.struct_size,
    field_end::<AddObj>(offset_of!(Host, add_obj)),
  );
  if status != OK {
    return status;
  }
  if host.add_fn.is_none() || host.add_obj.is_none() {
    return ERR_ARG;
  }
  OK
}

/// [OK] when the table a plugin filled carries what the host needs: the
/// same major version, a name and a `register_fn`.
pub fn plugin_check(plugin: &Plugin) -> Status {
  let status = abi_check(
    plugin.abi_version,
    plugin.struct_size,
    field_end::<Register>(offset_of!(Plugin, register_fn)),
  );
  if status != OK {
    return status;
  }
  // SAFETY: the name is a C string or NULL, a NULL is not read.
  let named = unsafe { !plugin.plugin_name.is_null() && plugin.plugin_name.read() != 0 };
  if !named || plugin.register_fn.is_none() {
    return ERR_ARG;
  }
  status
}
