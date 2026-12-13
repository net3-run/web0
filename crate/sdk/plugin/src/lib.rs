//! The plugin SDK of web0: write functions in Rust, build them into a dynamic
//! library, and the JavaScript of the page calls them directly.
//!
//! ```no_run
//! use web0_plugin::{export, plugin};
//!
//! #[plugin(name = "math")]
//! mod api {
//!   use web0_plugin::export;
//!
//!   /// Adds two numbers.
//!   #[export]
//!   pub fn add(a: u32, b: u32) -> u32 {
//!     a + b
//!   }
//!
//!   /// A point of the plane, crossed as `{ x, y }`.
//!   #[derive(web0_plugin::FromJs, web0_plugin::ToJs)]
//!   pub struct Point {
//!     x: f64,
//!     y: f64,
//!   }
//! }
//!
//! # fn main() {}
//! ```
//!
//! A function takes and answers with scalars, `String`, `&str`, `Option`, a
//! tuple of them (as a JS array), a `Vec` and a `struct` of them; the `value`
//! tag passes a JS value as it is. A struct crosses as an object whose keys are
//! the field names, interned once for the process by the host. An `i64` or a
//! `u64` crosses as a JS number inside the safe range of a double (±2^53) and
//! as a `BigInt` past it, both ways. A `Vec` reads the length of the array and
//! then each element; an array of more than `1 << 20` elements is refused.
//!
//! The bytes of a JS buffer cross without a copy: [`Buf`] reads them and
//! [`MutBuf`] writes them in place for the one call. A build with the sandbox of
//! V8 allocates the bytes a plugin gives back: [`OwnedBuf`] fills an allocation
//! of the host and commits it once, and [`PinnedBuf`] keeps the bytes of a value
//! past the call. A `Vec<u8>` stays a JS array; binary is the types above.
//!
//! A parameter left out is `None` for an `Option`, a TypeError for anything
//! else; a last `Rest<Value>` or `Vec<Value>` parameter takes the arguments the
//! signature does not name. An entry catches a panic where the plugin unwinds
//! and turns it into an `Error`.
//!
//! An `async fn` is an export like the others: it answers a Promise, the host
//! polls the future on the JS thread at once and again when the waker of a
//! pending poll fires, and [`spawn_blocking`] brings the result of a
//! thread of the pool back. The future is `'static`: an [`Env`], a borrow, a
//! [`Buf`] or a [`Value`] belongs to one call, so none crosses an `.await`;
//! keep a value with a [`Js`] handle or its bytes with a [`PinnedBuf`].
//!
//! A struct of [`resource`] crosses as an opaque handle: JS owns it, V8 drops
//! the value once the last reference goes, or the context does. A function
//! answers with [`Own::new`], reads through `&T`, writes through `&mut T` and
//! takes a value back with [`Take`], which closes the wrapper at once. A borrow
//! that would alias another one of the call is a TypeError. [`Env::keep`] holds a
//! value of JS across calls and [`Env::weak_ref`] observes one; [`Env::attach`]
//! writes a private slot of an object, where a handle keeps its callbacks so the
//! cycle of the handle and the callbacks stays in the heap of V8.
//!
//! A plugin acts on the windows of the client as what the host says it is: the
//! main script speaks for the application, a frame for the window it is the
//! page of, a worker for the window of its origin. [`Env::caller`] and
//! [`Env::capabilities`] answer at once; [`Env::create_window`],
//! [`Env::window`] and [`Env::run_on_ui`] travel to the UI thread and back
//! through a [`Call`] or a [`RunOnUi`], which wake the future of the plugin
//! without a runtime.
//!
//! The handles of a value of JS are ids of its context, not words of one call:
//! a value kept in a slot of the plugin names its object in any call of the
//! context, and [`Own::value`] and [`Js::value`] answer the object of the call
//! they run in. A [`Ref`] or a [`RefMut`] borrows a value for one call, and its
//! `value` answers the wrapper of that same call without a handle. A [`Take`]
//! closes the wrapper, so it has no object of its own to name.
//!
//! ```no_run
//! use web0_plugin::{Own, Take, export, plugin};
//!
//! #[plugin(name = "doc")]
//! mod api {
//!   use web0_plugin::{Own, Take, export};
//!
//!   /// A window JS owns; its bytes are outside the heap of Rust.
//!   #[web0_plugin::resource(external_size = Window::bytes)]
//!   pub struct Window {
//!     pub count: u32,
//!   }
//!
//!   impl Window {
//!     fn bytes(&self) -> usize {
//!       4096
//!     }
//!   }
//!
//!   /// Gives a window to JS.
//!   #[export]
//!   pub fn open() -> Own<Window> {
//!     Own::new(Window { count: 0 })
//!   }
//!
//!   /// Reads one.
//!   #[export]
//!   pub fn count(window: &Window) -> u32 {
//!     window.count
//!   }
//!
//!   /// Takes one back, which drops it at the end of the call.
//!   #[export]
//!   pub fn close(window: Take<Window>) -> u32 {
//!     window.count
//!   }
//! }
//!
//! # fn main() {}
//! ```
//!
//! A malformed name is a compile error:
//!
//! ```compile_fail
//! #[web0_plugin::export(js_name = "")]
//! fn empty() {}
//! ```
//!
//! ```compile_fail
//! #[derive(web0_plugin::FromJs)]
//! struct Bad {
//!   #[web0(js_name = "")]
//!   a: u32,
//! }
//! ```
//!
//! ```compile_fail
//! #[web0_plugin::plugin(name = "Bad-Name")]
//! mod bad {}
//! ```
//!
//! Two functions the page imports by one name, and a borrow of a scalar, are
//! compile errors as well:
//!
//! ```compile_fail
//! #[web0_plugin::plugin(name = "dup")]
//! mod dup {
//!   #[web0_plugin::export]
//!   fn a() {}
//!
//!   #[web0_plugin::export(js_name = "a")]
//!   fn b() {}
//! }
//! ```
//!
//! ```compile_fail
//! #[web0_plugin::plugin(name = "scalar")]
//! mod scalar {
//!   #[web0_plugin::export]
//!   pub fn add(a: &u32) -> u32 {
//!     *a
//!   }
//! }
//! ```
//!
//! `#[export(fast)]` is the assertion of the fast entry of 0307: a signature
//! the fast call cannot take is a compile error, with the reason of it, and
//! a plain `#[export]` takes the fast entry where the signature allows one.
//!
//! ```compile_fail
//! #[web0_plugin::export(fast)]
//! pub fn greet(who: String) -> String {
//!   who
//! }
//! # fn main() {}
//! ```
//!
//! An `async fn` answers a Promise, and its future is `'static`: a value of the
//! call cannot cross an `.await`, and the work of another thread takes no value
//! of the isolate.
//!
//! ```compile_fail
//! #[web0_plugin::plugin(name = "bad")]
//! mod bad {
//!   #[web0_plugin::export]
//!   pub async fn sum(bytes: web0_plugin::Buf<'_>) -> u64 {
//!     core::future::pending::<()>().await;
//!     bytes.len() as u64
//!   }
//! }
//! ```
//!
//! ```compile_fail
//! #[web0_plugin::plugin(name = "bad")]
//! mod bad {
//!   #[web0_plugin::export]
//!   pub async fn text(word: &str) -> u32 {
//!     core::future::pending::<()>().await;
//!     word.len() as u32
//!   }
//! }
//! ```
//!
//! ```compile_fail
//! fn run(bytes: web0_plugin::PinnedBuf) {
//!   let _ = web0_plugin::spawn_blocking(move || bytes.len());
//! }
//! ```
//!
//! ```compile_fail
//! fn run(value: web0_plugin::Js<()>) {
//!   let _ = web0_plugin::spawn_blocking(move || {
//!     let _ = &value;
//!   });
//! }
//! ```
//!
//! The page hands a function to the plugin as a [`JsFunction`]: [`Env::call`]
//! calls it on the thread of its context, with `this` and 0 to 4 arguments, and
//! [`Env::channel`] keeps it for the calls of another thread. A [`JsChannel`] is
//! `Send + Sync`: its future posts the call to the thread of the function and
//! wakes the future of the plugin, and its arguments are `ToJs + Send +
//! 'static`. An env and a function of one call do not cross an `.await`, so a
//! plugin keeps a channel in a static of its own.
//!
//! ```no_run
//! use web0_plugin::{Env, JsError, JsFunction, export};
//!
//! #[export]
//! pub fn twice(env: &Env<'_>, f: JsFunction<'_>, n: u32) -> Result<u32, JsError> {
//!   let first: u32 = env.call(&f, None, (n,))?;
//!   env.call(&f, None, (first,))
//! }
//! ```
//!
//! A resource may carry methods: `#[export] impl T` exports each method it marks
//! with `#[export]`, and the receiver of a method is `&self` or `&mut self`
//! (0308). The page calls a method on the wrapper object of the resource, and
//! the borrow of the receiver is the borrow of the call: it is held across a
//! function of the page the method calls, so a nested borrow of the same
//! resource is a TypeError rather than a second alias of the value.
//!
//! ```no_run
//! #[web0_plugin::plugin(name = "counter")]
//! mod api {
//!   use web0_plugin::{Own, export};
//!
//!   #[web0_plugin::resource]
//!   pub struct Counter {
//!     value: u32,
//!   }
//!
//!   #[export]
//!   impl Counter {
//!     #[export]
//!     pub fn get(&self) -> u32 {
//!       self.value
//!     }
//!
//!     #[export]
//!     pub fn add(&mut self, by: u32) -> u32 {
//!       self.value += by;
//!       self.value
//!     }
//!   }
//!
//!   #[export]
//!   pub fn make() -> Own<Counter> {
//!     Own::new(Counter { value: 0 })
//!   }
//! }
//! # fn main() {}
//! ```
//!
//! An async method, a receiver by value, a type that is no resource, and two
//! methods the page imports by one name are compile errors:
//!
//! ```compile_fail
//! #[web0_plugin::plugin(name = "bad")]
//! mod bad {
//!   #[web0_plugin::resource]
//!   pub struct Counter { value: u32 }
//!
//!   #[web0_plugin::export]
//!   impl Counter {
//!     #[web0_plugin::export]
//!     pub async fn get(&self) -> u32 { self.value }
//!   }
//! }
//! ```
//!
//! ```compile_fail
//! #[web0_plugin::plugin(name = "bad")]
//! mod bad {
//!   #[web0_plugin::resource]
//!   pub struct Counter { value: u32 }
//!
//!   #[web0_plugin::export]
//!   impl Counter {
//!     #[web0_plugin::export]
//!     pub fn into_value(self) -> u32 { self.value }
//!   }
//! }
//! ```
//!
//! ```compile_fail
//! #[web0_plugin::plugin(name = "bad")]
//! mod bad {
//!   pub struct Plain;
//!
//!   #[web0_plugin::export]
//!   impl Plain {
//!     #[web0_plugin::export]
//!     pub fn get(&self) -> u32 { 0 }
//!   }
//! }
//! ```
//!
//! ```compile_fail
//! #[web0_plugin::plugin(name = "bad")]
//! mod bad {
//!   #[web0_plugin::resource]
//!   pub struct Counter { value: u32 }
//!
//!   #[web0_plugin::export]
//!   impl Counter {
//!     #[web0_plugin::export]
//!     pub fn get(&self) -> u32 { self.value }
//!
//!     #[web0_plugin::export(js_name = "get")]
//!     pub fn value(&self) -> u32 { self.value }
//!   }
//! }
//! ```
//!
//! The plugin registers with the host through one of the two forms of
//! [`plugin`]: a module with the functions inside (`#[plugin(name = "math")]`
//! and `#[export]` on each), or a module of the calls with the functions named
//! elsewhere (`#[plugin(name = "math", fn_li = [math::add])]`). It writes the
//! metadata of its functions to the file of `WEB0_META_OUT` when the variable
//! is set at compile time, one record a line, for the JSDoc stubs of 0309.

#![warn(missing_docs)]

#[doc(hidden)]
pub mod async_;
#[doc(hidden)]
pub mod buffer;
#[doc(hidden)]
pub mod convert;
#[doc(hidden)]
pub mod entry;
#[doc(hidden)]
pub mod env;
#[doc(hidden)]
pub mod error;
#[doc(hidden)]
pub mod function;
#[doc(hidden)]
pub mod handle;
#[cfg(feature = "host")]
#[doc(hidden)]
pub mod host;
#[doc(hidden)]
pub mod task;

mod arena;
mod name_li;

pub use buffer::{Buf, MutBuf, OwnedBuf, PinnedBuf};
pub use convert::{FromJs, JsType, Rest, ToJs};
pub use env::{ArgLi, Env, Value};
pub use error::{ErrorKind, HostError, HostErrorKind, JsError};
pub use function::{CallArgs, JsChannel, JsFunction};
pub use handle::{Js, JsFn, Own, Ref, RefMut, Resource, Take, WeakJs};
#[cfg(feature = "host")]
pub use host::{
  Call, Caller, CallerKind, KeepAliveGuard, Mode, Nav, Rect, RunOnUi, Shape, ShowState,
  Subscription, Trust, Window, WindowCapabilities, WindowChange, WindowEvent, WindowEventKind,
  WindowId, WindowOptions, WindowState,
};
pub use name_li::NameLi;
pub use task::spawn_blocking;
pub use web0_plugin_derive::{FromJs, ToJs, export, plugin, resource};
pub use web0_plugin_sys::{
  EVENT_ALL, EVENT_BLURRED, EVENT_CLOSE, EVENT_CLOSED, EVENT_FOCUSED, EVENT_HIDDEN, EVENT_MOVED,
  EVENT_READY, EVENT_RESIZED, EVENT_SHOWN, EVENT_TITLE, EVENT_UNRESPONSIVE, SHAPE_ACCEPT_EVENTS,
  SHAPE_DECORATED, SHAPE_FOCUSABLE, SHAPE_FORWARD_MOUSE, SHAPE_FRAMELESS, SHAPE_FULLSCREEN,
  SHAPE_ON_TOP, SHAPE_RESIZABLE, SHAPE_TRANSPARENT,
};

/// The raw C ABI: the types of `embed/include/web0_plugin.h`, for the macros
/// the SDK makes and for a host of a test. A plugin writer does not need it.
#[doc(hidden)]
pub mod raw {
  pub use web0_plugin_sys::{
    ABI_VERSION, AddFn, AddMethod, AddObj, ArrGet, ArrNew, ArrSet, Attach, Attached, BlockingDesc,
    BlockingRun, Borrow, Buf, BufAbort, BufAlloc, BufCommit, BufLive, BufLiveAliveFn, BufLiveFn,
    BufLiveReleaseFn, BufNew, BufPin, BufPinFn, BufUnpinFn, CALLER_HOST, CALLER_PAGE,
    CALLER_WORKER, Call, CallCancel, CallResult, CallTake, CallToken, Caller, CallerGet,
    CallerKind, ChannelCall, ChannelDesc, ChannelDrop, ChannelEmit, ChannelNew, ChannelRun,
    ClosureCall, ClosureDesc, ContextFn, CreateFn, DropFn, DropKeep, DropWeak, ERR_ABI, ERR_ARG,
    ERR_BORROW, ERR_CLOSED, ERR_KIND_CUSTOM, ERR_KIND_ERROR, ERR_KIND_RANGE, ERR_KIND_TYPE,
    ERR_NO_WINDOW, ERR_NOT_ALLOWED, ERR_STATE, ERR_UNSUPPORTED, EVENT_ALL, EVENT_BLURRED,
    EVENT_CLOSE, EVENT_CLOSED, EVENT_FOCUSED, EVENT_HIDDEN, EVENT_MOVED, EVENT_READY,
    EVENT_RESIZED, EVENT_SHOWN, EVENT_TITLE, EVENT_UNRESPONSIVE, Entry, Env, ErrKind, Event,
    EventCb, EventKind, FastApiCallbackOptions, FastEntry, FastEnvOf, FastOneByteString, FnDesc,
    Future, FuturePoll, Handle, Host, Keep, KeepAliveAdd, KeepAliveRelease, Kept, KeyIntern,
    MAX_EXTERNAL_BYTES, MODE_FRAMELESS, MODE_FULLSCREEN, MODE_NORMAL, MODE_PET, MODE_TOOL,
    MODE_TRANSPARENT, Mode, NAV_ALLOW, NAV_DENY, NAV_EXTERNAL, Nav, OK, ObjDesc, ObjGet, ObjNew,
    ObjSet, OwnNew, OwnTake, PENDING, Plugin, Rect, Register, Release, SHAPE_ACCEPT_EVENTS,
    SHAPE_DECORATED, SHAPE_FOCUSABLE, SHAPE_FORWARD_MOUSE, SHAPE_FRAMELESS, SHAPE_FULLSCREEN,
    SHAPE_ON_TOP, SHAPE_RESIZABLE, SHAPE_TRANSPARENT, SHOW_FULLSCREEN, SHOW_MAXIMIZED,
    SHOW_MINIMIZED, SHOW_NORMAL, Show, Slot, SlotU, SpawnBlocking, Status, Str, TAG_BOOL, TAG_BUF,
    TAG_BUF_MUT, TAG_F64, TAG_FN, TAG_FUTURE, TAG_I32, TAG_I64, TAG_NONE, TAG_PTR, TAG_RES,
    TAG_STR, TAG_U32, TAG_U64, TAG_VALUE, THROW, TRUST_APP, TRUST_WEB, Tag, ThrowError, Trust,
    UiPost, UiRun, UiTask, Value, ValueCall, WIN_BOUNDS_GET, WIN_BOUNDS_SET, WIN_CLOSE, WIN_CREATE,
    WIN_DRAG, WIN_FOCUS, WIN_HIDE, WIN_IGNORE_MOUSE, WIN_MAXIMIZE, WIN_MINIMIZE, WIN_MOVE, WIN_OFF,
    WIN_ON, WIN_RESTORE, WIN_SET, WIN_SHAPE_SET, WIN_SHOW, WIN_TITLE_GET, WIN_TITLE_SET,
    WINCAP_DRAG, WINCAP_FORWARD_MOUSE, WINCAP_FRAMELESS, WINCAP_IGNORE_MOUSE, WINCAP_LIVE_SHAPE,
    WINCAP_MOVE, WINCAP_MULTI_WINDOW, WINCAP_ON_TOP, WINCAP_SHOW_HIDE, WINCAP_SKIP_TASKBAR,
    WINCAP_TRANSPARENT, WINCAP_TRAY, Waker, WeakGet, WeakRef, WindowCap, WindowChange,
    WindowIgnoreMouse, WindowKind, WindowMove, WindowOn, WindowOp, WindowOpFn, WindowOpU,
    WindowOptions, WindowShape, WindowState, abi_check, host_check, plugin_check,
  };
}
