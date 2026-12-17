//! Raw C ABI declarations of the web0 plugin interface. Each type is a
//! `web0_pl_*` of `embed/include/web0_plugin.h`, field by field. Both sides
//! must be built against the same ABI: a table of another version or another
//! length is refused with [ERR_ABI]. The safe layer over it is `web0_plugin`.

use core::{
  ffi::{c_char, c_void},
  marker::{PhantomData, PhantomPinned},
  mem::size_of,
  sync::atomic::AtomicU32,
};

/// The ABI this crate was built against. A table of another value, or one of
/// another length, is refused with [ERR_ABI].
///
/// 0x0001_000C (2509): `ui_post` takes no caller, the host names the caller of
/// the task from its own env; the life block of the bytes is checked by
/// reading its flag in place, with no entry of the table for it.
pub const ABI_VERSION: u32 = 0x0001_000C;

/// The result of a call across the boundary.
pub type Status = i32;

/// The call succeeded.
pub const OK: Status = 0;
/// The plugin threw, the exception hangs on the env.
pub const THROW: Status = 1;
/// The other side runs another ABI: another version, or a struct of another
/// length.
pub const ERR_ABI: Status = 2;
/// An argument of the call is malformed.
pub const ERR_ARG: Status = 3;
/// The value the call names is closed already: a resource that `own_take` took,
/// or a handle the plugin dropped.
pub const ERR_CLOSED: Status = 4;
/// The resource is borrowed by the call under way, so an exclusive borrow would
/// alias it.
pub const ERR_BORROW: Status = 5;
/// The future of the call is not ready: the host polls it again once the waker
/// of the poll fires; `ret` is untouched.
pub const PENDING: Status = 6;
/// The caller may not do this to the window: the capability model said no.
pub const ERR_NOT_ALLOWED: Status = 7;
/// The caller has no window: its frame is gone, a worker is of no window of its
/// own, or more than one window could be it.
pub const ERR_NO_WINDOW: Status = 8;
/// The platform cannot do it, or not at runtime.
pub const ERR_UNSUPPORTED: Status = 9;
/// The value is not in a state the call takes.
pub const ERR_STATE: Status = 10;

/// The JS class of an exception a plugin throws.
pub type ErrKind = i32;

pub const ERR_KIND_ERROR: ErrKind = 0;
pub const ERR_KIND_TYPE: ErrKind = 1;
pub const ERR_KIND_RANGE: ErrKind = 2;
pub const ERR_KIND_CUSTOM: ErrKind = 3;

/// The kind of payload a slot holds.
pub type Tag = i32;

/// An empty slot, what a zeroed slot is.
pub const TAG_NONE: Tag = 0;
pub const TAG_BOOL: Tag = 1;
pub const TAG_I32: Tag = 2;
pub const TAG_U32: Tag = 3;
/// A JS number inside the safe range of a double (±2^53), a BigInt past it;
/// the host reads both and answers the same way.
pub const TAG_I64: Tag = 4;
/// A JS number inside the safe range of a double (2^53), a BigInt past it.
pub const TAG_U64: Tag = 5;
pub const TAG_F64: Tag = 6;
/// A pointer, an opaque resource among them.
pub const TAG_PTR: Tag = 7;
/// Bytes to read, kept by the host until the call ends.
pub const TAG_BUF: Tag = 8;
/// UTF-8.
pub const TAG_STR: Tag = 9;
pub const TAG_VALUE: Tag = 10;
/// A pointer to a future.
pub const TAG_FUTURE: Tag = 11;
/// A wrapper object of a resource of the plugin: the slot holds the word of the
/// value, and the host refuses at the boundary an object that is not a wrapper.
pub const TAG_RES: Tag = 12;
/// Bytes to write in place for the call. The host refuses a buffer that is
/// shared, detached, immutable or resizable by JS, and a second exclusive
/// borrow of one backing store in the same call.
pub const TAG_BUF_MUT: Tag = 13;
/// A JS function the page handed to the plugin: the slot holds the word of the
/// value, [ValueCall] calls it and [ChannelNew] keeps it across threads.
pub const TAG_FN: Tag = 14;

/// The greatest number of arguments of one call, and of one descriptor of a
/// function or a method: a larger count is a pointer past the descriptor, not a
/// signature.
pub const MAX_ARGS: u32 = 32;

/// A JS context on its own thread, owned by the host.
#[repr(C)]
pub struct Env {
  _data: [u8; 0],
  _marker: PhantomData<(*mut u8, PhantomPinned)>,
}

/// Frees a resource of a type.
pub type DropFn = unsafe extern "C" fn(obj: *mut c_void);

/// The waker of a pending poll: `ctx` is an id of the process, not a pointer,
/// and `wake` may be called from any thread.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Waker {
  pub ctx: u64,
  pub wake: Option<unsafe extern "C" fn(ctx: u64)>,
}

/// One poll of a future: OK with the value in `ret`, [PENDING] with `ret`
/// untouched, or [THROW] with the exception on the env.
pub type FuturePoll =
  unsafe extern "C" fn(env: *mut Env, data: *mut c_void, waker: Waker, ret: *mut Slot) -> Status;

/// A future a plugin hands to the host. `data` is the whole allocation of the
/// plugin; `drop(data)` frees it once on the thread of the env, and `poll`
/// never frees it.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Future {
  pub abi_version: u32,
  pub struct_size: u32,
  pub data: *mut c_void,
  pub poll: Option<FuturePoll>,
  pub drop: Option<DropFn>,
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
  unsafe extern "C" fn(env: *mut Env, arg_li: *const Slot, argc: u32, ret: *mut Slot) -> Status;

/// The fast entry of 0307, where the signature allows one: the truth of its
/// signature is in the tags of the descriptor. The receiver of the call comes
/// first, then one argument per tag of `arg_tag_li` (a pointer to a one byte
/// string where the tag is [TAG_STR]), and the options of the fast call last.
pub type FastEntry = *mut c_void;

/// The one byte string of a fast call, as V8 hands it over: the bytes are
/// UTF-8 and live for the call, on the stack of the caller.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct FastOneByteString {
  pub data: *const u8,
  pub len: u32,
}

/// The options of a fast call, as V8 hands them over: the isolate the call
/// runs on, and the data of the template behind it, which the entry reads
/// through the host alone. Only the isolate is read from Rust.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct FastApiCallbackOptions {
  pub isolate: *mut c_void,
  pub data: *mut c_void,
}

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
  /// `argc` names, one per parameter: UTF-8 C strings, `None` where the
  /// plugin names none.
  pub arg_name_li: *const *const c_char,
  /// The fast entry of 0307, null where the signature allows none.
  pub fast_entry: FastEntry,
}

// SAFETY: a descriptor is plain data; a shared reference only reads it, and
// the strings and tags it points at live for the process.
unsafe impl Sync for FnDesc {}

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

// SAFETY: a descriptor is plain data; a shared reference only reads it, and the
// strings, the addresses and the drop it names live for the process.
unsafe impl Sync for ObjDesc {}

/// A handle of a value of JS the plugin keeps: the slot of the table of the
/// context with the generation of the entry, 0 for none.
pub type Handle = u64;

/// The greatest number of bytes a resource may report as external memory: a
/// value past it is a bug of the plugin, and the host refuses the value with
/// [ERR_ARG]. One tebibyte.
pub const MAX_EXTERNAL_BYTES: usize = 1 << 40;

/// One call of a closure, with the `data` of its descriptor in place of the env
/// of the plugin.
pub type ClosureCall = unsafe extern "C" fn(
  env: *mut Env,
  data: *mut c_void,
  arg_li: *const Slot,
  argc: u32,
  ret: *mut Slot,
) -> Status;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ClosureDesc {
  pub abi_version: u32,
  pub struct_size: u32,
  pub data: *mut c_void,
  pub call: Option<ClosureCall>,
  /// `None` for a closure that holds nothing to free.
  pub drop: Option<DropFn>,
}

/// Work of the plugin on a thread of the pool of the host: `run` has no env,
/// no V8 and no host call, and `drop` frees the allocation after it.
pub type BlockingRun = unsafe extern "C" fn(data: *mut c_void);

#[repr(C)]
#[derive(Clone, Copy)]
pub struct BlockingDesc {
  pub abi_version: u32,
  pub struct_size: u32,
  pub data: *mut c_void,
  pub run: Option<BlockingRun>,
  pub drop: Option<DropFn>,
}

/// The host runs a blocking descriptor on a thread of its pool.
pub type SpawnBlocking = unsafe extern "C" fn(env: *mut Env, desc: *const BlockingDesc) -> Status;

/// The host calls a function of the page with `recv` as `this`: the answer
/// crosses as `ret_tag` into `ret`, an exception answers [THROW] and leaves
/// the text of it in `thrown_message`, borrowed for the call.
pub type ValueCall = unsafe extern "C" fn(
  env: *mut Env,
  fn_slot: *const Slot,
  recv: *const Slot,
  arg_li: *const Slot,
  argc: u32,
  ret_tag: Tag,
  ret: *mut Slot,
  thrown_message: *mut Str,
) -> Status;

/// One call of a channel on the thread of the context: `fn` is the word of the
/// function the channel keeps, and `data` the allocation of the plugin.
pub type ChannelRun =
  unsafe extern "C" fn(env: *mut Env, fn_word: Value, data: *mut c_void) -> Status;

/// The work of one channel call. `run` runs on the sequence of the context,
/// then `drop(data)` frees the allocation exactly once, or in place of the run
/// where the call was cancelled or its context closed.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct ChannelDesc {
  pub abi_version: u32,
  pub struct_size: u32,
  pub data: *mut c_void,
  pub run: Option<ChannelRun>,
  pub drop: Option<DropFn>,
}

/// The host keeps the JS function `fn` and names it with an id, never 0.
pub type ChannelNew =
  unsafe extern "C" fn(env: *mut Env, fn_slot: *const Slot, out_id: *mut u64) -> Status;
/// The host posts one call of the channel on the sequence of its context.
pub type ChannelCall =
  unsafe extern "C" fn(id: u64, desc: *const ChannelDesc, waker: Waker) -> Status;
/// The host posts one call of the channel that wakes nothing.
pub type ChannelEmit = unsafe extern "C" fn(id: u64, desc: *const ChannelDesc) -> Status;
/// The host lets the channel go and cancels the calls that did not run.
pub type ChannelDrop = unsafe extern "C" fn(id: u64);
/// The host takes a method of a resource type: the descriptor of a function
/// whose arg 0 is the receiver of [TAG_RES], and whose `argc` is 1 plus the
/// declared arguments.
pub type AddMethod =
  unsafe extern "C" fn(host: *const Host, type_id: *const c_void, desc: *const FnDesc) -> Status;

/// Who calls, as the host fills it. `window_id` is a hint the UI thread checks
/// again; `context` is an id of the process, not a pointer; `token_hi` and
/// `token_lo` are the words of the frame or worker token, 0 for the host; and
/// `origin` is borrowed for the call.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Caller {
  pub abi_version: u32,
  pub struct_size: u32,
  pub kind: CallerKind,
  pub window_id: i64,
  pub context: u64,
  pub token_hi: u64,
  pub token_lo: u64,
  pub origin: Str,
}

/// The kind of a caller.
pub type CallerKind = i32;

/// The startup script, which speaks for the application.
pub const CALLER_HOST: CallerKind = 0;
/// A frame of a page.
pub const CALLER_PAGE: CallerKind = 1;
/// A worker of the page.
pub const CALLER_WORKER: CallerKind = 2;

/// A rectangle in screen points: the content area of a window.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Rect {
  pub x: i32,
  pub y: i32,
  pub width: i32,
  pub height: i32,
}

/// What a window is doing now.
pub type Show = i32;

pub const SHOW_NORMAL: Show = 0;
pub const SHOW_MINIMIZED: Show = 1;
pub const SHOW_MAXIMIZED: Show = 2;
pub const SHOW_FULLSCREEN: Show = 3;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct WindowState {
  pub bounds: Rect,
  pub show: Show,
  pub on_top: i32,
  pub focused: i32,
}

/// One window operation on its way to the UI thread. `waker` names the poll of
/// the plugin that waits for it, or is the zero waker where the plugin asks for
/// nothing.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Call {
  pub abi_version: u32,
  pub struct_size: u32,
  pub waker: Waker,
}

/// The token of one call the host runs, 0 for none.
pub type CallToken = u64;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct CallResult {
  pub abi_version: u32,
  pub struct_size: u32,
  pub status: Status,
  pub code: i32,
  pub window_id: i64,
  pub generation: u32,
  pub cap: u32,
  pub subscription: u64,
  pub state: WindowState,
  pub message: Str,
}

/// The bits of the shape of a window.
pub const SHAPE_FRAMELESS: u32 = 1 << 0;
pub const SHAPE_TRANSPARENT: u32 = 1 << 1;
pub const SHAPE_ON_TOP: u32 = 1 << 2;
pub const SHAPE_FULLSCREEN: u32 = 1 << 3;
pub const SHAPE_RESIZABLE: u32 = 1 << 4;
pub const SHAPE_DECORATED: u32 = 1 << 5;
pub const SHAPE_ACCEPT_EVENTS: u32 = 1 << 6;
pub const SHAPE_FORWARD_MOUSE: u32 = 1 << 7;
/// The window takes the keyboard focus.
pub const SHAPE_FOCUSABLE: u32 = 1 << 8;

/// The trust of a window.
pub type Trust = i32;

pub const TRUST_APP: Trust = 0;
pub const TRUST_WEB: Trust = 1;

/// Where a top level navigation that leaves the trusted origins goes.
pub type Nav = i32;

pub const NAV_EXTERNAL: Nav = 0;
pub const NAV_DENY: Nav = 1;
pub const NAV_ALLOW: Nav = 2;

/// The preset of `open`: one number stands for a combination of the shape
/// bits, and a switch the caller wrote overrides the bit of the preset (1303).
pub type Mode = i32;

pub const MODE_NORMAL: Mode = 0;
pub const MODE_FRAMELESS: Mode = 1;
pub const MODE_TRANSPARENT: Mode = 2;
pub const MODE_TOOL: Mode = 3;
pub const MODE_PET: Mode = 4;
pub const MODE_FULLSCREEN: Mode = 5;

/// What a [WIN_CREATE] asks for. A side of `min_*`/`max_*` of 0 or less keeps
/// the default; `center` puts the window in the middle of the screen, which is
/// the default, unless `x` and `y` say where the content origin goes;
/// `background` packs 0xRRGGBBAA, where `has_background` says the caller wrote
/// one; `show` of 0 keeps the window off the screen until `ready`; `parent` is
/// the id of the window this one belongs above, 0 for none.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct WindowOptions {
  pub abi_version: u32,
  pub struct_size: u32,
  pub url: Str,
  pub bounds: Rect,
  pub trust: Trust,
  pub nav: Nav,
  pub shape: u32,
  pub shape_have: u32,
  pub cap: u32,
  pub mode: Mode,
  pub min_width: i32,
  pub min_height: i32,
  pub max_width: i32,
  pub max_height: i32,
  pub x: i32,
  pub y: i32,
  pub center: i32,
  pub title: Str,
  pub background: u32,
  pub has_background: i32,
  pub skip_taskbar: i32,
  pub show: i32,
  pub parent: i64,
}

/// The bits of the capabilities of the platform.
pub const WINCAP_MULTI_WINDOW: u32 = 1 << 0;
pub const WINCAP_FRAMELESS: u32 = 1 << 1;
pub const WINCAP_TRANSPARENT: u32 = 1 << 2;
pub const WINCAP_ON_TOP: u32 = 1 << 3;
pub const WINCAP_SKIP_TASKBAR: u32 = 1 << 4;
pub const WINCAP_IGNORE_MOUSE: u32 = 1 << 5;
pub const WINCAP_FORWARD_MOUSE: u32 = 1 << 6;
pub const WINCAP_MOVE: u32 = 1 << 7;
pub const WINCAP_DRAG: u32 = 1 << 8;
pub const WINCAP_TRAY: u32 = 1 << 9;
pub const WINCAP_LIVE_SHAPE: u32 = 1 << 10;
pub const WINCAP_SHOW_HIDE: u32 = 1 << 11;

/// The kind of a window event.
pub type EventKind = i32;

pub const EVENT_MOVED: EventKind = 0;
pub const EVENT_RESIZED: EventKind = 1;
pub const EVENT_FOCUSED: EventKind = 2;
pub const EVENT_BLURRED: EventKind = 3;
pub const EVENT_CLOSED: EventKind = 4;
pub const EVENT_SHOWN: EventKind = 5;
pub const EVENT_HIDDEN: EventKind = 6;
/// The first document of the window finished loading.
pub const EVENT_READY: EventKind = 7;
/// The window was asked to close; a subscriber of a builtin module may
/// prevent it.
pub const EVENT_CLOSE: EventKind = 8;
/// The text of the title bar changed.
pub const EVENT_TITLE: EventKind = 9;
/// The page of the window stopped answering.
pub const EVENT_UNRESPONSIVE: EventKind = 10;

/// Every kind of this ABI, as the mask of `window_on`.
pub const EVENT_ALL: u32 = 0x7ff;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Event {
  pub kind: EventKind,
  pub window_id: i64,
  pub generation: u32,
  pub state: WindowState,
}

/// One event of a window, on the thread of the context that subscribed.
pub type EventCb = unsafe extern "C" fn(env: *mut Env, data: *mut c_void, event: *const Event);

/// The work of the plugin on the UI thread; `run` calls neither V8 nor the host.
pub type UiRun = unsafe extern "C" fn(data: *mut c_void) -> Status;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct UiTask {
  pub abi_version: u32,
  pub struct_size: u32,
  pub data: *mut c_void,
  pub run: Option<UiRun>,
  pub drop: Option<DropFn>,
}

/// The host fills the identity of the caller.
pub type CallerGet = unsafe extern "C" fn(env: *mut Env, out: *mut Caller) -> Status;
/// The host answers the capabilities of the platform.
pub type WindowCap = unsafe extern "C" fn(env: *mut Env, out: *mut u32) -> Status;

/// The host runs a task of the plugin on the UI thread. The identity of the
/// caller is the one of the env, which the host reads itself.
pub type UiPost = unsafe extern "C" fn(
  env: *mut Env,
  task: *const UiTask,
  call: *const Call,
  out_token: *mut CallToken,
) -> Status;
/// The host answers the result of a call, or [PENDING].
pub type CallTake =
  unsafe extern "C" fn(env: *mut Env, token: CallToken, out: *mut CallResult) -> Status;
/// The host lets a call go.
pub type CallCancel = unsafe extern "C" fn(env: *mut Env, token: CallToken);
/// The kind of a window operation, the kinds of the UI side
/// (`embed/plugin/window_op.h`).
pub type WindowKind = i32;

pub const WIN_CREATE: WindowKind = 0;
pub const WIN_CLOSE: WindowKind = 1;
pub const WIN_SHOW: WindowKind = 2;
pub const WIN_HIDE: WindowKind = 3;
pub const WIN_BOUNDS_GET: WindowKind = 4;
pub const WIN_BOUNDS_SET: WindowKind = 5;
pub const WIN_MOVE: WindowKind = 6;
pub const WIN_DRAG: WindowKind = 7;
pub const WIN_IGNORE_MOUSE: WindowKind = 8;
pub const WIN_SHAPE_SET: WindowKind = 9;
pub const WIN_ON: WindowKind = 10;
pub const WIN_OFF: WindowKind = 11;
pub const WIN_TITLE_GET: WindowKind = 12;
pub const WIN_TITLE_SET: WindowKind = 13;
pub const WIN_FOCUS: WindowKind = 14;
pub const WIN_MINIMIZE: WindowKind = 15;
pub const WIN_MAXIMIZE: WindowKind = 16;
pub const WIN_RESTORE: WindowKind = 17;
pub const WIN_SET: WindowKind = 18;

/// What a [WIN_BOUNDS_SET] or a [WIN_SET] changes: a null `bounds` keeps the
/// content area, a null `title` keeps the text of the title bar, and a
/// `shape_have` of 0 keeps the shape.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct WindowChange {
  pub bounds: *const Rect,
  pub title: *const Str,
  pub shape: u32,
  pub shape_have: u32,
}

/// The position of a [WIN_MOVE].
#[repr(C)]
#[derive(Clone, Copy)]
pub struct WindowMove {
  pub x: i32,
  pub y: i32,
}

/// Whether the mouse of a window goes below, and whether its moves still come.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct WindowIgnoreMouse {
  pub ignore: i32,
  pub forward: i32,
}

/// The bits of a [WIN_SHAPE_SET], and the ones the caller wrote.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct WindowShape {
  pub bits: u32,
  pub have: u32,
}

/// The subscription of a [WIN_ON].
#[repr(C)]
#[derive(Clone, Copy)]
pub struct WindowOn {
  pub kind_mask: u32,
  pub cb: Option<EventCb>,
  pub data: *mut c_void,
  pub drop: Option<DropFn>,
  pub out_subscription: *mut u64,
}

/// The parameters of one window operation, as its kind names them.
#[repr(C)]
#[derive(Clone, Copy)]
pub union WindowOpU {
  pub options: *const WindowOptions,
  pub change: WindowChange,
  pub move_to: WindowMove,
  pub ignore_mouse: WindowIgnoreMouse,
  pub shape: WindowShape,
  pub title: Str,
  pub on: WindowOn,
  pub subscription: u64,
}

/// One window operation: the kind, the window the caller has in hand, and the
/// parameters of the kind. The identity of the caller is the one of the
/// context, which the host reads itself.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct WindowOp {
  pub abi_version: u32,
  pub struct_size: u32,
  pub kind: WindowKind,
  pub window_id: i64,
  pub u: WindowOpU,
}

/// The host runs one window operation: `call` may be null where the plugin
/// asks for nothing, and `out_token` is filled on [OK], 0 for a subscription.
pub type WindowOpFn = unsafe extern "C" fn(
  env: *mut Env,
  op: *const WindowOp,
  call: *const Call,
  out_token: *mut CallToken,
) -> Status;

/// Registration: the host takes one function descriptor.
pub type AddFn = unsafe extern "C" fn(host: *const Host, desc: *const FnDesc) -> Status;
/// Registration: the host takes one resource type descriptor.
pub type AddObj = unsafe extern "C" fn(host: *const Host, desc: *const ObjDesc) -> Status;
/// The host interns a property name and answers its id, 0 for none.
pub type KeyIntern = unsafe extern "C" fn(env: *mut Env, key: *const c_char, len: usize) -> u32;
/// The host makes an empty object.
pub type ObjNew = unsafe extern "C" fn(env: *mut Env) -> Value;
/// The host reads a property as `tag`, NONE where it is missing.
pub type ObjGet =
  unsafe extern "C" fn(env: *mut Env, obj: Value, key: u32, tag: Tag, out: *mut Slot) -> Status;
/// The host writes a property from a slot.
pub type ObjSet =
  unsafe extern "C" fn(env: *mut Env, obj: Value, key: u32, value: *const Slot) -> Status;
/// The host makes an array of `len` empty elements.
pub type ArrNew = unsafe extern "C" fn(env: *mut Env, len: u32) -> Value;
/// The host reads one element as `tag`, NONE past the end.
pub type ArrGet =
  unsafe extern "C" fn(env: *mut Env, arr: Value, at: u32, tag: Tag, out: *mut Slot) -> Status;
/// The host writes one element from a slot.
pub type ArrSet =
  unsafe extern "C" fn(env: *mut Env, arr: Value, at: u32, value: *const Slot) -> Status;
/// The host reads `len` elements from `at` in one call, one slot of `out` each.
pub type ArrGetBatch = unsafe extern "C" fn(
  env: *mut Env,
  arr: Value,
  at: u32,
  tag: Tag,
  out: *mut Slot,
  len: u32,
) -> Status;
/// The host writes `len` elements from `at` in one call, one slot of `value_li`
/// each.
pub type ArrSetBatch = unsafe extern "C" fn(
  env: *mut Env,
  arr: Value,
  at: u32,
  value_li: *const Slot,
  len: u32,
) -> Status;
/// The host throws an exception of `kind` on the env; a custom one wears
/// `class_name` as its name, and a code with `has_code` set as its `code`.
pub type ThrowError = unsafe extern "C" fn(
  env: *mut Env,
  kind: ErrKind,
  message: *const c_char,
  message_len: usize,
  class_name: *const c_char,
  class_name_len: usize,
  code: i32,
  has_code: i32,
);
/// Hands the functions and the resource types of a plugin to the host.
pub type Register = unsafe extern "C" fn(host: *const Host) -> Status;
/// A JS context came up on its own thread.
pub type ContextFn = unsafe extern "C" fn(env: *mut Env) -> Status;
/// A JS context is going away on its own thread.
pub type Release = unsafe extern "C" fn(env: *mut Env);

/// The host maps the isolate of a fast call to the env of the context that
/// lives there, null where none does (0307). The reads of it touch no handle
/// and no heap of V8, which the fast call forbids.
pub type FastEnvOf = unsafe extern "C" fn(isolate: *mut c_void) -> *mut Env;

/// Counts one keep-alive demand of the context of `env`: the app stays up
/// while no window is left and a demand is there (2003).
pub type KeepAliveAdd = unsafe extern "C" fn(env: *mut Env) -> Status;

/// Gives one keep-alive demand of the context of `env` back. A release of no
/// demand is a no-op.
pub type KeepAliveRelease = unsafe extern "C" fn(env: *mut Env) -> Status;

/// The host takes a box of the type and makes the wrapper object of it.
pub type OwnNew = unsafe extern "C" fn(
  env: *mut Env,
  type_id: *const c_void,
  data: *mut c_void,
  external_size: usize,
  out: *mut Slot,
) -> Status;
/// The box of a wrapper goes back to the plugin, which drops it.
pub type OwnTake = unsafe extern "C" fn(
  env: *mut Env,
  value: Value,
  type_id: *const c_void,
  out: *mut *mut c_void,
) -> Status;
/// The plugin reads the box of a wrapper until the call ends.
pub type Borrow = unsafe extern "C" fn(
  env: *mut Env,
  value: Value,
  type_id: *const c_void,
  exclusive: i32,
  out: *mut *mut c_void,
) -> Status;
/// The host writes a value into a private slot of an object.
pub type Attach =
  unsafe extern "C" fn(env: *mut Env, obj: Value, key: u32, value: *const Slot) -> Status;
/// The host reads a private slot of an object into a slot, NONE where none.
pub type Attached =
  unsafe extern "C" fn(env: *mut Env, obj: Value, key: u32, out: *mut Slot) -> Status;
/// The host keeps a value for the context and answers its handle.
pub type Keep = unsafe extern "C" fn(env: *mut Env, value: *const Slot) -> Handle;
/// The host reads the value of a strong handle.
pub type Kept = unsafe extern "C" fn(env: *mut Env, handle: Handle, out: *mut Slot) -> Status;
/// The host lets a strong handle go.
pub type DropKeep = unsafe extern "C" fn(env: *mut Env, handle: Handle);
/// The host observes a value without keeping it and answers its handle.
pub type WeakRef = unsafe extern "C" fn(env: *mut Env, value: *const Slot) -> Handle;
/// The host reads the value of a weak handle.
pub type WeakGet = unsafe extern "C" fn(env: *mut Env, handle: Handle, out: *mut Slot) -> Status;
/// The host lets a weak handle go.
pub type DropWeak = unsafe extern "C" fn(env: *mut Env, handle: Handle);
/// The host makes a JS function of a closure.
pub type CreateFn =
  unsafe extern "C" fn(env: *mut Env, desc: *const ClosureDesc, out: *mut Slot) -> Status;

/// A pin of the bytes of a value of JS: 0 for none. `buf_unpin` releases a pin
/// once, and the close of a context releases the ones left.
pub type BufPin = u64;

/// The host allocates bytes inside the sandbox of V8 and holds them until a
/// commit or an abort.
pub type BufAlloc =
  unsafe extern "C" fn(env: *mut Env, len: usize, data: *mut *mut u8, token: *mut u64) -> Status;
/// The host wraps the allocation `token` in a `Uint8Array` of `len` bytes.
pub type BufCommit =
  unsafe extern "C" fn(env: *mut Env, token: u64, len: usize, out: *mut Slot) -> Status;
/// The host frees an allocation that was not committed.
pub type BufAbort = unsafe extern "C" fn(env: *mut Env, token: u64);
/// The host allocates bytes inside the sandbox, copies them, and wraps them in a
/// `Uint8Array`.
pub type BufNew =
  unsafe extern "C" fn(env: *mut Env, data: *const u8, len: usize, out: *mut Slot) -> Status;
/// The host pins the backing store of a value and answers its bytes.
pub type BufPinFn = unsafe extern "C" fn(
  env: *mut Env,
  value: Value,
  data: *mut *const u8,
  len: *mut usize,
  pin: *mut BufPin,
) -> Status;
/// The host releases a pin once.
pub type BufUnpinFn = unsafe extern "C" fn(env: *mut Env, pin: BufPin);

/// The life of the bytes of a context, opaque to the plugin: a reference keeps
/// the flag readable after the context closed and freed its stores. The block
/// is the two 32-bit atomics of the host, the reference count then the flag the
/// SDK reads in place; a plugin makes no call of the host to check it.
#[repr(C)]
pub struct BufLive {
  /// The references of the host and of the values of the plugin.
  _refs: AtomicU32,
  /// 1 while the bytes of the context live, 0 once it closed.
  pub alive: AtomicU32,
}

/// The host takes a reference to the life of the bytes of the context.
pub type BufLiveFn = unsafe extern "C" fn(env: *mut Env) -> *mut BufLive;
/// The host gives a reference back.
pub type BufLiveReleaseFn = unsafe extern "C" fn(live: *mut BufLive);

/// What the host offers. The groups are appended card by card.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Host {
  pub abi_version: u32,
  pub struct_size: u32,
  /// Called from `register_fn` of a plugin, once per process.
  pub add_fn: Option<AddFn>,
  pub add_obj: Option<AddObj>,
  /// The values and the exceptions, on the thread of the env.
  pub key_intern: Option<KeyIntern>,
  pub obj_new: Option<ObjNew>,
  pub obj_get: Option<ObjGet>,
  pub obj_set: Option<ObjSet>,
  pub arr_new: Option<ArrNew>,
  pub arr_get: Option<ArrGet>,
  pub arr_set: Option<ArrSet>,
  /// The batch of the elements (2303), one call per range.
  pub arr_get_batch: Option<ArrGetBatch>,
  pub arr_set_batch: Option<ArrSetBatch>,
  pub throw_error: Option<ThrowError>,
  /// The handles, on the thread of the env.
  pub own_new: Option<OwnNew>,
  pub own_take: Option<OwnTake>,
  pub borrow: Option<Borrow>,
  pub attach: Option<Attach>,
  pub attached: Option<Attached>,
  pub keep: Option<Keep>,
  pub kept: Option<Kept>,
  pub drop_keep: Option<DropKeep>,
  pub weak_ref: Option<WeakRef>,
  pub weak_get: Option<WeakGet>,
  pub drop_weak: Option<DropWeak>,
  pub create_fn: Option<CreateFn>,
  /// The bytes, on the thread of the env.
  pub buf_alloc: Option<BufAlloc>,
  pub buf_commit: Option<BufCommit>,
  pub buf_abort: Option<BufAbort>,
  pub buf_new: Option<BufNew>,
  pub buf_pin: Option<BufPinFn>,
  pub buf_unpin: Option<BufUnpinFn>,
  pub buf_live: Option<BufLiveFn>,
  pub buf_live_release: Option<BufLiveReleaseFn>,
  /// The pool of the host, for the work a plugin runs off the thread of its
  /// context.
  pub spawn_blocking: Option<SpawnBlocking>,
  /// The windows and the UI thread, appended after the pool (1302).
  pub caller_get: Option<CallerGet>,
  pub window_cap: Option<WindowCap>,
  pub window_op: Option<WindowOpFn>,
  pub ui_post: Option<UiPost>,
  pub call_take: Option<CallTake>,
  pub call_cancel: Option<CallCancel>,
  /// The callbacks, the channels and the methods, appended after the windows
  /// (0308).
  pub value_call: Option<ValueCall>,
  pub channel_new: Option<ChannelNew>,
  pub channel_call: Option<ChannelCall>,
  pub channel_emit: Option<ChannelEmit>,
  pub channel_drop: Option<ChannelDrop>,
  pub add_method: Option<AddMethod>,
  /// The fast call (0307).
  pub fast_env_of: Option<FastEnvOf>,
  /// The keep-alive of the context (2003).
  pub keep_alive_add: Option<KeepAliveAdd>,
  pub keep_alive_release: Option<KeepAliveRelease>,
}

/// What a plugin is. The host allocates `size_of::<Plugin>()` zeroed bytes and
/// calls `web0_plugin_main`, which fills every field.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Plugin {
  /// The ABI the plugin was built against, and the bytes of this struct.
  pub abi_version: u32,
  pub struct_size: u32,
  /// UTF-8 and not empty, the name of the module `web0:<plugin_name>`.
  pub plugin_name: *const c_char,
  /// Once per process, after `web0_plugin_main`.
  pub register_fn: Option<Register>,
  pub context_created: Option<ContextFn>,
  pub context_destroyed: Option<Release>,
}

/// [OK] when a struct of the other side is the one of this ABI: the version and
/// the length both equal what this crate declares.
pub const fn abi_check<T>(version: u32, size: u32) -> Status {
  if version == ABI_VERSION && size as usize == size_of::<T>() {
    OK
  } else {
    ERR_ABI
  }
}

/// [OK] when the table of the host is the one of this ABI and every entry is
/// there.
pub fn host_check(host: &Host) -> Status {
  let status = abi_check::<Host>(host.abi_version, host.struct_size);
  if status != OK {
    return status;
  }
  let present = [
    host.add_fn.is_some(),
    host.add_obj.is_some(),
    host.key_intern.is_some(),
    host.obj_new.is_some(),
    host.obj_get.is_some(),
    host.obj_set.is_some(),
    host.arr_new.is_some(),
    host.arr_get.is_some(),
    host.arr_set.is_some(),
    host.arr_get_batch.is_some(),
    host.arr_set_batch.is_some(),
    host.throw_error.is_some(),
    host.own_new.is_some(),
    host.own_take.is_some(),
    host.borrow.is_some(),
    host.attach.is_some(),
    host.attached.is_some(),
    host.keep.is_some(),
    host.kept.is_some(),
    host.drop_keep.is_some(),
    host.weak_ref.is_some(),
    host.weak_get.is_some(),
    host.drop_weak.is_some(),
    host.create_fn.is_some(),
    host.buf_alloc.is_some(),
    host.buf_commit.is_some(),
    host.buf_abort.is_some(),
    host.buf_new.is_some(),
    host.buf_pin.is_some(),
    host.buf_unpin.is_some(),
    host.buf_live.is_some(),
    host.buf_live_release.is_some(),
    host.spawn_blocking.is_some(),
    host.caller_get.is_some(),
    host.window_cap.is_some(),
    host.window_op.is_some(),
    host.ui_post.is_some(),
    host.call_take.is_some(),
    host.call_cancel.is_some(),
    host.value_call.is_some(),
    host.channel_new.is_some(),
    host.channel_call.is_some(),
    host.channel_emit.is_some(),
    host.channel_drop.is_some(),
    host.add_method.is_some(),
    host.fast_env_of.is_some(),
    host.keep_alive_add.is_some(),
    host.keep_alive_release.is_some(),
  ];
  if !present.iter().all(|entry| *entry) {
    return ERR_ARG;
  }
  OK
}

/// [OK] when the table a plugin filled is the one of this ABI: a name and a
/// `register_fn`.
pub fn plugin_check(plugin: &Plugin) -> Status {
  let status = abi_check::<Plugin>(plugin.abi_version, plugin.struct_size);
  if status != OK {
    return status;
  }
  // SAFETY: the name is a C string or NULL, a NULL is not read.
  let named = unsafe { !plugin.plugin_name.is_null() && plugin.plugin_name.read() != 0 };
  if !named || plugin.register_fn.is_none() {
    return ERR_ARG;
  }
  OK
}
