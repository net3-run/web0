//! The SDK against a host of the tests: every function of the plugin module
//! runs through its entry with slots the tests fill, and the values the host
//! keeps stay in a table of the test process.

use core::{
  ffi::{CStr, c_char, c_void},
  mem::{offset_of, size_of},
  ptr, slice, str,
};
use std::{
  alloc::{GlobalAlloc, Layout, System},
  cell::{Cell, RefCell},
  collections::BTreeMap,
  mem::take,
  slice::from_raw_parts,
  sync::{
    Mutex, MutexGuard, OnceLock,
    atomic::{AtomicBool, AtomicUsize, Ordering},
    mpsc::channel,
  },
  thread::{JoinHandle, spawn},
};

use web0_plugin::{
  entry,
  env::swap_host,
  raw::{self, Env, Host, Slot, SlotU, Str, Tag},
};

thread_local! {
  // The allocations of the thread while a test counts them.
  static ALLOCATION: Cell<usize> = const { Cell::new(0) };
  static COUNTING: Cell<bool> = const { Cell::new(false) };
}

/// The allocator of the process: the system one, and a count of the allocations
/// of the thread while [`count_allocations`] watches. A buffer of JS crosses a
/// call without one.
struct CountingAlloc;

unsafe impl GlobalAlloc for CountingAlloc {
  unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
    count_allocation();
    unsafe { System.alloc(layout) }
  }

  unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
    unsafe { System.dealloc(ptr, layout) }
  }

  unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
    count_allocation();
    unsafe { System.realloc(ptr, layout, new_size) }
  }
}

#[global_allocator]
static ALLOCATOR: CountingAlloc = CountingAlloc;

fn count_allocation() {
  // The thread may be tearing down its local storage: then no test counts.
  let _ = COUNTING.try_with(|counting| {
    if counting.get() {
      ALLOCATION.with(|count| count.set(count.get() + 1));
    }
  });
}

/// Watches the allocations of this thread until it goes.
struct AllocationWatch;

impl Drop for AllocationWatch {
  fn drop(&mut self) {
    let _ = COUNTING.try_with(|counting| counting.set(false));
  }
}

/// Runs `f` and answers its value with the number of allocations of the thread
/// it made.
fn count_allocations<R>(f: impl FnOnce() -> R) -> (R, usize) {
  ALLOCATION.with(|count| count.set(0));
  let watch = AllocationWatch;
  COUNTING.with(|counting| counting.set(true));
  let value = f();
  drop(watch);
  (value, ALLOCATION.with(Cell::get))
}

#[web0_plugin::plugin(
  name = "test",
  context_created = api::created,
  context_destroyed = api::destroyed
)]
mod api {
  use core::{
    future::Future,
    mem::forget,
    pin::Pin,
    sync::atomic::{AtomicI32, AtomicUsize, Ordering},
    task::{Context, Poll},
  };
  use std::{cell::RefCell, sync::mpsc::Receiver, thread};

  use web0_plugin::{
    Buf, Env, FromJs, JsChannel, JsError, JsFn, JsFunction, JsType, Mode, MutBuf, Own, OwnedBuf,
    PinnedBuf, Rect, Rest, Shape, Take, ToJs, Value, Window, WindowChange, WindowId, WindowOptions,
    export, raw as web0_plugin_raw,
    raw::{OK, SHAPE_TRANSPARENT, Status},
    spawn_blocking,
  };

  /// The window `id`, as the calls of a test name it.
  fn window_of(id: WindowId) -> Window {
    Env::window(id)
  }

  /// Adds two numbers.
  #[export]
  pub fn add(a: u32, b: u32) -> u32 {
    a + b
  }

  /// Answers what it got, or nothing.
  #[export]
  pub fn opt(a: Option<u32>) -> Option<u32> {
    a
  }

  /// Greets a name.
  #[export]
  pub fn greet(who: String) -> String {
    format!("hello, {who}")
  }

  /// Answers the borrowed text as an owned one.
  #[export]
  pub fn echo(text: &str) -> String {
    text.to_owned()
  }

  /// A pair as a JS array.
  #[export]
  pub fn pair(a: u32) -> (u32, u32) {
    (a, a + 1)
  }

  /// The length of a point.
  #[export]
  pub fn point_len(p: Point) -> f64 {
    (p.x * p.x + p.y * p.y).sqrt()
  }

  /// A point as a JS object.
  #[export]
  pub fn make_point(x: f64, y: f64) -> Point {
    Point { x, y }
  }

  /// Counts the arguments the signature does not name.
  #[export]
  pub fn take(a: u32, rest: Rest<Value>) -> u32 {
    a + u32::try_from(rest.0.len()).unwrap_or(u32::MAX)
  }

  /// A list as a JS array.
  #[export]
  pub fn list(n: u32) -> Vec<u32> {
    (0..n).collect()
  }

  /// A function of the signature a fast entry takes.
  #[export(fast)]
  pub fn fast_add(a: f64) -> f64 {
    a + 1.0
  }

  /// A helper the page does not see.
  #[export(skip)]
  pub fn hidden() -> u32 {
    0
  }

  /// Sums the numbers of an array.
  #[export]
  pub fn sum_list(value_li: Vec<u32>) -> u32 {
    value_li.iter().sum()
  }

  /// Sums a pair, which crosses as an array of two.
  #[export]
  pub fn tuple_sum(pair: (u32, u32)) -> u32 {
    pair.0 + pair.1
  }

  /// Counts the values the signature does not name.
  #[export]
  pub fn take_vec(a: u32, rest: Vec<Value>) -> u32 {
    a + u32::try_from(rest.len()).unwrap_or(u32::MAX)
  }

  /// Answers an `i32` as it came.
  #[export]
  pub fn i32_echo(v: i32) -> i32 {
    v
  }

  /// Answers a `bool` as it came.
  #[export]
  pub fn bool_echo(v: bool) -> bool {
    v
  }

  /// Answers an `i64` as it came.
  #[export]
  pub fn i64_echo(v: i64) -> i64 {
    v
  }

  /// Answers a `u64` as it came.
  #[export]
  pub fn u64_echo(v: u64) -> u64 {
    v
  }

  /// Answers an `f64` as it came.
  #[export]
  pub fn f64_echo(v: f64) -> f64 {
    v
  }

  /// Answers an `Option` field, absent from the object where it is None.
  #[export]
  pub fn opt_field_sum(value: OptField) -> u32 {
    value.a + value.b.unwrap_or(0)
  }

  /// An object with an optional field.
  #[export]
  pub fn make_opt_field(a: u32) -> OptField {
    OptField { a, b: None }
  }

  /// A struct with an `Option` field.
  #[derive(FromJs, ToJs)]
  pub struct OptField {
    pub a: u32,
    pub b: Option<u32>,
  }

  /// Throws, with a code.
  #[export]
  pub fn fail() -> Result<u32, JsError> {
    Err(JsError::range_error("out of the line").with_code(7))
  }

  /// Falls with a panic.
  #[export]
  pub fn boom() -> u32 {
    panic!("the plugin fell")
  }

  /// A point of the plane.
  #[derive(FromJs, ToJs, Debug, PartialEq)]
  pub struct Point {
    pub x: f64,
    pub y: f64,
  }

  /// A struct whose field the JS side names another way.
  #[derive(FromJs)]
  pub struct Named {
    #[web0(js_name = "n")]
    pub name: String,
  }

  /// Reads the renamed field.
  #[export]
  pub fn named_len(named: Named) -> u32 {
    u32::try_from(named.name.len()).unwrap_or(u32::MAX)
  }

  /// The meters the plugin dropped, counted.
  pub static METER_DROPPED: AtomicUsize = AtomicUsize::new(0);
  /// The closures the plugin dropped, counted.
  pub static CLOSURE_DROPPED: AtomicUsize = AtomicUsize::new(0);

  /// What a closure of the tests holds.
  pub struct Counted;

  impl Drop for Counted {
    fn drop(&mut self) {
      CLOSURE_DROPPED.fetch_add(1, Ordering::SeqCst);
    }
  }

  /// A value whose drop the tests count.
  #[web0_plugin::resource]
  pub struct Meter {
    pub size: u32,
  }

  impl Drop for Meter {
    fn drop(&mut self) {
      METER_DROPPED.fetch_add(1, Ordering::SeqCst);
    }
  }

  /// A value that reports bytes outside the heap of Rust.
  #[web0_plugin::resource(external_size = Slab::bytes)]
  pub struct Slab {
    pub len: u32,
  }

  impl Slab {
    fn bytes(&self) -> usize {
      usize::try_from(self.len).unwrap_or(0)
    }
  }

  /// A meter for JS to own.
  #[export]
  pub fn make_meter(size: u32) -> Own<Meter> {
    Own::new(Meter { size })
  }

  /// The size of a meter JS gives back, which drops it at once.
  #[export]
  pub fn take_meter(meter: Take<Meter>) -> u32 {
    meter.size
  }

  /// The size of a borrowed meter.
  #[export]
  pub fn meter_size(meter: &Meter) -> u32 {
    meter.size
  }

  /// Two shared borrows of one value.
  #[export]
  pub fn sum_two(first: &Meter, second: &Meter) -> u32 {
    first.size + second.size
  }

  /// A shared borrow and an exclusive one of the same value: the second is
  /// refused.
  #[export]
  pub fn twice(first: &Meter, second: &mut Meter) -> u32 {
    first.size + second.size
  }

  /// A slab that reports its bytes.
  #[export]
  pub fn make_slab(len: u32) -> Own<Slab> {
    Own::new(Slab { len })
  }

  /// The length of a slab JS gives back.
  #[export]
  pub fn take_slab(slab: Take<Slab>) -> u32 {
    slab.len
  }

  /// A meter with a callback in one of its private slots.
  #[export]
  pub fn meter_with_cb(env: &Env, size: u32, cb: Value) -> Result<Own<Meter>, JsError> {
    let key = env.key("on");
    let meter = env.own(Meter { size })?;
    env.attach(meter.value(env)?, key, &cb)?;
    Ok(meter)
  }

  /// Whether the object carries a private slot of that name.
  #[export]
  pub fn has_private(env: &Env, obj: Value, name: String) -> Result<bool, JsError> {
    let key = env.key(&name);
    Ok(
      env
        .attached::<Value>(obj, key, "the private slot")?
        .is_some(),
    )
  }

  /// Keeps the value, reads it by its handle, and lets it go.
  #[export]
  pub fn keep_and_read(env: &Env, value: Value) -> Result<bool, JsError> {
    let kept = env.keep(&value)?;
    Ok(!kept.value(env)?.is_empty())
  }

  /// Observes the value and answers whether it is gone.
  #[export]
  pub fn weak_gone(env: &Env, value: Value) -> Result<bool, JsError> {
    let weak = env.weak_ref(&value)?;
    Ok(weak.value(env)?.is_none())
  }

  /// The plugin takes a context of its own.
  pub unsafe extern "C" fn created(_env: *mut web0_plugin_raw::Env) -> Status {
    OK
  }

  /// The context goes away.
  pub unsafe extern "C" fn destroyed(_env: *mut web0_plugin_raw::Env) {}

  /// The lies of the tests the plugin dropped, counted.
  pub static LIE_DROPPED: AtomicUsize = AtomicUsize::new(0);

  /// A value that reports more bytes than a resource may.
  #[web0_plugin::resource(external_size = Lie::bytes)]
  pub struct Lie;

  impl Lie {
    fn bytes(&self) -> usize {
      usize::MAX
    }
  }

  impl Drop for Lie {
    fn drop(&mut self) {
      LIE_DROPPED.fetch_add(1, Ordering::SeqCst);
    }
  }

  /// A value whose bytes are a lie: the host refuses it, and the value is the one
  /// of the plugin still.
  #[export]
  pub fn make_lie() -> Own<Lie> {
    Own::new(Lie)
  }

  /// A JS function that answers the number it closed over.
  #[export]
  pub fn make_answer(env: &Env, n: u32) -> Result<JsFn, JsError> {
    let counted = Counted;
    env.create_function(move |_env, _arg| {
      let _ = &counted;
      Ok(n)
    })
  }

  /// A JS function that throws the error of the page.
  #[export]
  pub fn make_failing(env: &Env) -> Result<JsFn, JsError> {
    env.create_function(|_env: Env<'_>, _arg| {
      Err::<u32, JsError>(JsError::type_error("the page failed"))
    })
  }

  /// A JS function that answers undefined.
  #[export]
  pub fn make_void(env: &Env) -> Result<JsFn, JsError> {
    env.create_function(|_env: Env<'_>, _arg| Ok::<(), JsError>(()))
  }

  /// The arguments of the channel calls of the tests the plugin dropped,
  /// counted.
  pub static PROBE_DROPPED: AtomicUsize = AtomicUsize::new(0);

  /// An argument of a channel call whose drop the tests count.
  pub struct Probe(pub u32);

  impl Drop for Probe {
    fn drop(&mut self) {
      PROBE_DROPPED.fetch_add(1, Ordering::SeqCst);
    }
  }

  impl web0_plugin::JsType for Probe {
    const TAG: web0_plugin_raw::Tag = web0_plugin_raw::TAG_U32;
    const NAME: &'static str = "number";
  }

  impl ToJs for Probe {
    unsafe fn to_slot(&self, _env: &Env<'_>) -> Result<web0_plugin_raw::Slot, JsError> {
      Ok(u32_slot_of(self.0))
    }
  }

  fn u32_slot_of(value: u32) -> web0_plugin_raw::Slot {
    web0_plugin_raw::Slot {
      tag: web0_plugin_raw::TAG_U32,
      u: web0_plugin_raw::SlotU { u32: value },
    }
  }

  /// Awaits a call of the stashed channel with an argument whose drop the
  /// tests count: a refused call frees the block once.
  #[export]
  pub async fn stashed_probe() -> Result<u32, JsError> {
    let channel = STASHED_CHANNEL
      .with(|slot| slot.borrow().clone())
      .ok_or_else(|| JsError::error("no channel"))?;
    let answer: u32 = channel.call_async((Probe(7),)).await?;
    Ok(answer)
  }

  /// Calls the function of the page with `this` and two arguments.
  #[export]
  pub fn call_fn(
    env: &Env<'_>,
    f: JsFunction<'_>,
    this: Value,
    a: u32,
    b: u32,
  ) -> Result<u32, JsError> {
    env.call(&f, Some(this), (a, b))
  }

  /// Calls the function of the page with no receiver and no argument.
  #[export]
  pub fn call_fn_none(env: &Env<'_>, f: JsFunction<'_>) -> Result<u32, JsError> {
    env.call(&f, None, ())
  }

  /// Keeps the function of the page, reads it by its handle, and calls it.
  #[export]
  pub fn keep_and_call(env: &Env<'_>, f: JsFunction<'_>, a: u32) -> Result<u32, JsError> {
    let kept = env.keep(&f)?;
    let again = kept.value(env)?;
    if again.is_empty() {
      return Err(JsError::error("the kept function is gone"));
    }
    let value: u32 = env.call(&f, None, (a,))?;
    Ok(value)
  }

  /// Keeps the function of the page as a channel, and stashes the channel.
  #[export]
  pub fn stash_channel(env: &Env<'_>, f: JsFunction<'_>) -> Result<u64, JsError> {
    let channel = env.channel(&f)?;
    let id = channel.id();
    STASHED_CHANNEL.with(|slot| *slot.borrow_mut() = Some(channel));
    Ok(id)
  }

  /// Awaits one call of the stashed channel: the channel is `'static`, so the
  /// future of an async function carries it.
  #[export]
  pub async fn stashed_sum(a: u32, b: u32) -> Result<u32, JsError> {
    let channel = STASHED_CHANNEL
      .with(|slot| slot.borrow().clone())
      .ok_or_else(|| JsError::error("no channel"))?;
    let sum: u32 = channel.call_async((a, b)).await?;
    Ok(sum)
  }

  /// Posts a call of the stashed channel that wakes nothing.
  #[export]
  pub fn emit_stashed(a: u32) -> Result<u32, JsError> {
    STASHED_CHANNEL.with(|slot| {
      let channel = slot.borrow();
      let channel = channel
        .as_ref()
        .ok_or_else(|| JsError::error("no channel"))?;
      channel.emit((a,))?;
      Ok(0)
    })
  }

  /// Lets the stashed channel go.
  #[export]
  pub fn drop_stashed_channel() -> u32 {
    STASHED_CHANNEL.with(|slot| {
      slot.borrow_mut().take();
    });
    0
  }

  /// Posts a call of the stashed channel from another thread: the channel is
  /// the one thing of a function that crosses a thread.
  #[export]
  pub fn emit_from_thread() -> Result<u32, JsError> {
    let channel = STASHED_CHANNEL
      .with(|slot| slot.borrow().clone())
      .ok_or_else(|| JsError::error("no channel"))?;
    thread::spawn(move || channel.emit((7u32,)))
      .join()
      .map_err(|_| JsError::error("the thread fell"))?
      .map(|()| 0)
  }

  /// A counter JS owns, with methods on its prototype.
  #[web0_plugin::resource]
  pub struct Counter {
    pub value: u32,
  }

  #[export]
  impl Counter {
    /// Reads the value.
    #[export]
    pub fn get(&self) -> u32 {
      self.value
    }

    /// Adds to the value, and answers it.
    #[export]
    pub fn add(&mut self, by: u32) -> u32 {
      self.value += by;
      self.value
    }

    /// Fails with the error of the plugin.
    #[export]
    pub fn fail(&self) -> Result<u32, JsError> {
      Err(JsError::type_error("no value"))
    }

    /// Counts the arguments the signature does not name.
    #[export]
    pub fn count_rest(&self, rest: Rest<Value>) -> u32 {
      u32::try_from(rest.0.len()).unwrap_or(u32::MAX)
    }
  }

  /// A counter JS owns.
  #[export]
  pub fn make_counter(value: u32) -> Own<Counter> {
    Own::new(Counter { value })
  }

  /// Borrows a counter for the call and calls the function of the page while
  /// the borrow is held: a nested borrow of the same counter is refused.
  #[export]
  pub fn bump_through(
    env: &Env<'_>,
    counter: &mut Counter,
    f: JsFunction<'_>,
    by: u32,
  ) -> Result<u32, JsError> {
    counter.value += by;
    let value = counter.value;
    let _nested: u32 = env.call(&f, None, ())?;
    Ok(value)
  }

  /// The sum of the bytes of a buffer to read.
  #[export]
  pub fn sum_buf(bytes: Buf<'_>) -> u64 {
    bytes.iter().copied().map(u64::from).sum()
  }

  /// Fills the bytes of a buffer to write, and answers its length.
  #[export]
  pub fn fill_buf(mut bytes: MutBuf<'_>, value: u32) -> u32 {
    bytes.fill(value as u8);
    u32::try_from(bytes.len()).unwrap_or(u32::MAX)
  }

  /// A buffer the host allocated, filled with `value`.
  #[export]
  pub fn make_buf(env: &Env, len: u32, value: u32) -> Result<OwnedBuf, JsError> {
    let mut bytes = OwnedBuf::new(env, len as usize)?;
    bytes.as_mut_slice().fill(value as u8);
    Ok(bytes)
  }

  /// A buffer made of the bytes the plugin holds: one copy on the way out.
  #[export]
  pub fn copy_buf(text: String) -> OwnedBuf {
    OwnedBuf::from(text.into_bytes())
  }

  /// An empty buffer of the host.
  #[export]
  pub fn empty_buf(env: &Env) -> Result<OwnedBuf, JsError> {
    OwnedBuf::new(env, 0)
  }

  /// An allocation the plugin lets go without committing.
  #[export]
  pub fn drop_buf(env: &Env, len: u32) -> Result<(), JsError> {
    drop(OwnedBuf::new(env, len as usize)?);
    Ok(())
  }

  /// The sum of the bytes of a pinned value.
  #[export]
  pub fn pin_sum(env: &Env, value: Value) -> Result<u64, JsError> {
    let pinned = env.pin(value)?;
    Ok(pinned.iter().copied().map(u64::from).sum())
  }

  /// Pins a value and forgets the pin: only the close of the context frees it.
  #[export]
  pub fn pin_forget(env: &Env, value: Value) -> Result<u32, JsError> {
    let pinned = env.pin(value)?;
    let len = u32::try_from(pinned.len()).unwrap_or(u32::MAX);
    forget(pinned);
    Ok(len)
  }

  /// Takes a slice of the bytes of the plugin, gives the value to JS, and reads
  /// the slice after the commit: the value keeps its bytes, so the slice lives.
  #[export]
  pub fn copy_then_slot(env: &Env, text: String) -> Result<u32, JsError> {
    let buf = OwnedBuf::from(text.into_bytes());
    let bytes = buf.as_slice();
    // SAFETY: the env is the one of the call.
    let _ = unsafe { ToJs::to_slot(&buf, env) }?;
    Ok(u32::try_from(bytes.len()).unwrap_or(u32::MAX))
  }

  /// Gives a value to JS twice: the second time is a refusal.
  #[export]
  pub fn commit_twice(env: &Env, text: String) -> Result<u32, JsError> {
    let buf = OwnedBuf::from(text.into_bytes());
    // SAFETY: the env is the one of the call.
    let _ = unsafe { ToJs::to_slot(&buf, env) }?;
    // SAFETY: the env is the one of the call.
    match unsafe { ToJs::to_slot(&buf, env) } {
      Ok(_) => Ok(0),
      Err(_) => Ok(1),
    }
  }

  /// The bytes of the plugin as a boxed slice: one copy on the way out.
  #[export]
  pub fn copy_box(text: String) -> OwnedBuf {
    OwnedBuf::from(text.into_bytes().into_boxed_slice())
  }

  /// A buffer of the host kept past the call, for the test of a close.
  #[export]
  pub fn stash_buf(env: &Env, len: u32) -> Result<u32, JsError> {
    let buf = OwnedBuf::new(env, len as usize)?;
    STASHED_BUF.with(|slot| *slot.borrow_mut() = Some(buf));
    Ok(0)
  }

  /// The length of the stashed buffer: 0 once the context closed.
  #[export]
  pub fn stash_buf_len() -> u32 {
    STASHED_BUF.with(|slot| {
      slot.borrow().as_ref().map_or(0, |buf| {
        u32::try_from(buf.as_slice().len()).unwrap_or(u32::MAX)
      })
    })
  }

  /// A pin kept past the call, for the test of a close.
  #[export]
  pub fn stash_pin(env: &Env, value: Value) -> Result<u32, JsError> {
    let pinned = env.pin(value)?;
    STASHED_PIN.with(|slot| *slot.borrow_mut() = Some(pinned));
    Ok(0)
  }

  /// The length of the stashed pin: 0 once the context closed.
  #[export]
  pub fn stash_pin_len() -> u32 {
    STASHED_PIN.with(|slot| {
      slot
        .borrow()
        .as_ref()
        .map_or(0, |buf| u32::try_from(buf.len()).unwrap_or(u32::MAX))
    })
  }

  /// Lets the stashed buffer go, in whatever context the call runs.
  #[export]
  pub fn drop_stash_buf() -> u32 {
    STASHED_BUF.with(|slot| {
      slot.borrow_mut().take();
    });
    0
  }

  /// A future that is ready at once.
  #[export]
  pub async fn async_add(a: u32, b: u32) -> u32 {
    a + b
  }

  /// A future that answers an error.
  #[export]
  pub async fn async_fail() -> Result<u32, JsError> {
    Err(JsError::type_error("no future"))
  }

  /// A future that is pending once, then ready.
  #[export]
  pub async fn async_yield() -> u32 {
    YieldOnce(false).await;
    7
  }

  /// A future that holds a pinned buffer across an await.
  #[export]
  pub async fn async_pin_sum(bytes: PinnedBuf) -> u64 {
    YieldOnce(false).await;
    bytes.iter().copied().map(u64::from).sum()
  }

  /// A future that waits for a thread of the pool, gated by the test.
  #[export]
  pub async fn async_gated() -> Result<u32, JsError> {
    let receiver = GATE.with(|gate| gate.borrow_mut().take());
    let receiver = receiver.ok_or_else(|| JsError::error("no gate"))?;
    spawn_blocking(move || receiver.recv().unwrap_or(0)).await
  }

  /// The work of the pool whose closure the tests count when it drops.
  #[export]
  pub async fn async_counted() -> Result<u32, JsError> {
    let counted = Counted;
    spawn_blocking(move || {
      let _ = &counted;
      1u32
    })
    .await
  }

  /// The identity of the context, as the host filled it.
  #[export]
  pub fn who(env: &Env) -> Result<String, JsError> {
    Ok(env.caller()?.origin)
  }

  /// What the platform can do, as three bits a test reads.
  #[export]
  pub fn cap_bits(env: &Env) -> Result<u32, JsError> {
    let caps = env.capabilities()?;
    Ok(
      u32::from(caps.multi_window)
        | (u32::from(caps.show_hide) << 1)
        | (u32::from(caps.move_window) << 2),
    )
  }

  /// Opens a window of the host.
  #[export]
  pub async fn open_window() -> Result<WindowId, JsError> {
    Ok(Env::create_window(WindowOptions::new("index.html")).await?)
  }

  /// Opens a window of the host with the shape of 1303: a preset, the least
  /// size, and a window that stays off the screen.
  #[export]
  pub async fn open_shaped_window() -> Result<WindowId, JsError> {
    let options = WindowOptions {
      mode: Some(Mode::Pet),
      min_size: Some((320, 240)),
      show: false,
      parent: Some(WindowId::from_raw(5)),
      ..WindowOptions::new("pet.html")
    };
    Env::create_window(options).await.map_err(JsError::from)
  }

  /// Shows a window and reads its content bounds.
  #[export]
  pub async fn show_and_bounds(id: WindowId) -> Result<u32, JsError> {
    window_of(id).show().await?;
    let state = window_of(id).bounds().await?;
    Ok(u32::try_from(state.bounds.width).unwrap_or(0))
  }

  /// Reads the text of the title bar of a window, as its length in bytes: the
  /// answer of the host rides in the message of the result.
  #[export]
  pub async fn window_title(id: WindowId) -> Result<u32, JsError> {
    let title = window_of(id).title().await?;
    Ok(u32::try_from(title.len()).unwrap_or(u32::MAX))
  }

  /// Writes the text of the title bar of a window.
  #[export]
  pub async fn set_title(id: WindowId, title: String) -> Result<(), JsError> {
    window_of(id).set_title(title).await.map_err(JsError::from)
  }

  /// One call of each of the operations of 1303 that take no value but the id.
  #[export]
  pub async fn window_focus(id: WindowId) -> Result<(), JsError> {
    window_of(id).focus().await.map_err(JsError::from)
  }

  #[export]
  pub async fn window_minimize(id: WindowId) -> Result<(), JsError> {
    window_of(id).minimize().await.map_err(JsError::from)
  }

  #[export]
  pub async fn window_maximize(id: WindowId) -> Result<(), JsError> {
    window_of(id).maximize().await.map_err(JsError::from)
  }

  #[export]
  pub async fn window_restore(id: WindowId) -> Result<(), JsError> {
    window_of(id).restore().await.map_err(JsError::from)
  }

  /// Changes the bounds, the title and the shape of a window in one round trip.
  #[export]
  pub async fn window_set(id: WindowId) -> Result<(), JsError> {
    let change = WindowChange {
      bounds: Some(Rect {
        x: 3,
        y: 4,
        width: 500,
        height: 400,
      }),
      title: Some("pet".into()),
      shape: Some(Shape::none().set(SHAPE_TRANSPARENT, true)),
    };
    window_of(id).set(change).await.map_err(JsError::from)
  }

  /// Runs a closure on the UI thread of the host.
  #[export]
  pub async fn ui_sum(n: u32) -> Result<u32, JsError> {
    Env::run_on_ui(move || n + 1).await
  }

  /// The events the callback of the subscription of a test heard.
  pub static WATCHED: AtomicUsize = AtomicUsize::new(0);

  /// The kind of the event the callback heard last, as the ABI names it.
  pub static LAST_KIND: AtomicI32 = AtomicI32::new(-1);

  /// Subscribes to the events of a window, holding a counted value.
  #[export]
  pub fn watch(env: &Env<'_>, id: WindowId) -> Result<u64, JsError> {
    WATCHED.store(0, Ordering::SeqCst);
    LAST_KIND.store(-1, Ordering::SeqCst);
    let counted = Counted;
    let sub = window_of(id).on(env, web0_plugin_raw::EVENT_ALL, move |event| {
      let _ = &counted;
      LAST_KIND.store(event.kind.abi(), Ordering::SeqCst);
      WATCHED.fetch_add(1, Ordering::SeqCst);
    })?;
    Ok(sub.0)
  }

  /// Stops the events of a subscription.
  #[export]
  pub fn unwatch(env: &Env<'_>, sub: u64) -> Result<(), JsError> {
    window_of(WindowId::from_raw(0)).off(env, web0_plugin::Subscription(sub))
  }

  /// A future whose poll panics.
  pub struct PanicOnce;

  impl Future for PanicOnce {
    type Output = u32;

    fn poll(self: Pin<&mut Self>, _context: &mut Context<'_>) -> Poll<u32> {
      panic!("the future panicked")
    }
  }

  /// A future whose first poll panics.
  #[export]
  pub async fn async_panic() -> u32 {
    PanicOnce.await
  }

  /// A value whose conversion to JS panics.
  pub struct PanicValue;

  impl JsType for PanicValue {
    const TAG: web0_plugin_raw::Tag = web0_plugin_raw::TAG_U32;
    const NAME: &'static str = "number";
  }

  impl ToJs for PanicValue {
    unsafe fn to_slot(&self, _env: &Env<'_>) -> Result<web0_plugin_raw::Slot, JsError> {
      panic!("the conversion panicked")
    }
  }

  /// A future that answers with a value whose conversion panics.
  #[export]
  pub async fn async_panic_tojs() -> PanicValue {
    PanicValue
  }

  /// A future that is pending on its first poll and wakes the context then.
  pub struct YieldOnce(pub bool);

  impl Future for YieldOnce {
    type Output = ();

    fn poll(mut self: Pin<&mut Self>, context: &mut Context<'_>) -> Poll<Self::Output> {
      if self.0 {
        return Poll::Ready(());
      }
      self.0 = true;
      context.waker().wake_by_ref();
      Poll::Pending
    }
  }

  thread_local! {
    /// The receiver of the work of the pool a test gates.
    pub static GATE: RefCell<Option<Receiver<u32>>> = const { RefCell::new(None) };
  }

  thread_local! {
    // The values the tests of a close keep past their call.
    static STASHED_BUF: RefCell<Option<OwnedBuf>> = const { RefCell::new(None) };
    static STASHED_PIN: RefCell<Option<PinnedBuf>> = const { RefCell::new(None) };
    // The channel of the function of the page a test keeps across threads.
    static STASHED_CHANNEL: RefCell<Option<JsChannel>> = const { RefCell::new(None) };
  }

  /// Adds on the fast path of 0307: the entry the tests call directly.
  #[export]
  pub fn fast_h(a: u32, b: u32) -> u32 {
    a + b
  }

  /// The length of the text of a fast call.
  #[export]
  pub fn fast_len(text: &str) -> u32 {
    text.len() as u32
  }

  /// Answers a narrow number as the wide kind of its tag.
  #[export]
  pub fn fast_narrow(v: i8) -> i32 {
    v as i32
  }

  /// Answers nothing, as the fast call takes a void back.
  #[export]
  pub fn fast_void(v: u32) {
    let _ = v;
  }

  /// Fails on the fast path: the entry answers the default of the answer.
  #[export]
  pub fn fast_fail(a: u32) -> Result<u32, JsError> {
    Err(JsError::error(format!("the fast call fails: {a}")))
  }

  /// Panics on the fast path: the entry answers the default of the answer.
  #[export]
  pub fn fast_boom(a: u32) -> u32 {
    let _ = a;
    panic!("the fast call fell")
  }

  /// Asserts the fast entry of the signature at compile time.
  #[export(fast)]
  pub fn fast_assert(v: i32) -> i32 {
    v
  }

  /// A value whose drop panics: the drop the host calls across the ABI must
  /// catch the panic and let the process go on.
  #[web0_plugin::resource]
  pub struct Bomb;

  impl Drop for Bomb {
    fn drop(&mut self) {
      panic!("the drop of the bomb")
    }
  }

  /// Gives JS a value whose drop panics.
  #[export]
  pub fn make_bomb() -> Own<Bomb> {
    Own::new(Bomb)
  }

  /// Gives JS a function whose closure holds a value whose drop panics.
  #[export]
  pub fn make_bomb_fn(env: &Env<'_>) -> Result<JsFn, JsError> {
    let bomb = Bomb;
    env.create_function(move |_env, _arg| {
      let _ = &bomb;
      Ok(0u32)
    })
  }
}

/// A value of the host of the tests.
#[derive(Clone, Debug, PartialEq)]
enum Value {
  Bool(bool),
  I32(i32),
  U32(u32),
  I64(i64),
  U64(u64),
  F64(f64),
  Str(String),
  Obj(BTreeMap<u32, Value>),
  Arr(Vec<Option<Value>>),
  /// The wrapper object of the resource `at`.
  Res(usize),
  /// The JS function of the closure `at`.
  Fn(usize),
  /// The buffer `at` of the host.
  Buf(usize),
  None,
}

/// One buffer the host holds: the bytes and the checks the host makes of a
/// buffer to write.
struct HostBuf {
  bytes: Vec<u8>,
  shared: bool,
  detached: bool,
  immutable: bool,
  resizable: bool,
  /// The pins of the buffer: a buffer to write is refused while one lives.
  pins: usize,
}

/// One allocation of the host, waiting for a commit.
struct Allocation {
  used: bool,
  generation: u32,
  bytes: Vec<u8>,
}

/// The life of the bytes of the context, as the host of the tests keeps it: a
/// value of the plugin holds a reference, and the close marks it dead.
struct FakeLive {
  refs: AtomicUsize,
  alive: AtomicBool,
}

/// The value a promise settled with, copied out of the slot of the poll: the
/// record of the host is shared between its thread and the test thread, and a
/// slot names pointers of one of them.
#[derive(Clone, Copy)]
struct Settled {
  tag: Tag,
  bits: u64,
}

impl Settled {
  fn of(slot: &Slot) -> Self {
    let bits = match slot.tag {
      raw::TAG_BOOL => (unsafe { slot.u.b }) as u64,
      raw::TAG_I32 => (unsafe { slot.u.i32 }) as u64,
      raw::TAG_U32 => (unsafe { slot.u.u32 }) as u64,
      raw::TAG_I64 => (unsafe { slot.u.i64 }) as u64,
      raw::TAG_U64 => unsafe { slot.u.u64 },
      raw::TAG_F64 => unsafe { slot.u.f64 }.to_bits(),
      _ => 0,
    };
    Self {
      tag: slot.tag,
      bits,
    }
  }

  fn u32(self) -> u32 {
    self.bits as u32
  }

  fn u64(self) -> u64 {
    self.bits
  }
}

/// The promise of one async function of the plugin (0306).
#[derive(Clone)]
enum Promise {
  Pending,
  Resolved(Settled),
  Rejected(Thrown),
}

/// One future the host still polls: the head the plugin handed over, its waker
/// id, and the promise the host made of it. The head is kept as an address,
/// with the two calls the host runs of it.
struct FakeFuture {
  id: u64,
  poll: Option<raw::FuturePoll>,
  drop: Option<raw::DropFn>,
  data: usize,
  promise: Promise,
  // The host dropped the future: the record keeps the promise of the test.
  finished: bool,
}

/// One resource the host holds for a wrapper object.
struct Held {
  type_id: usize,
  // The box the plugin gave over, as an address.
  ptr: usize,
  bytes: usize,
  drop: Option<raw::DropFn>,
  // The box went back to the plugin, or the value was dropped.
  taken: bool,
  shared: i32,
  exclusive: bool,
  dropped: usize,
}

/// One value of the handle table of the context.
struct Kept {
  generation: u32,
  weak: bool,
  value: Option<Value>,
  used: bool,
}

/// A resource type the plugin registered.
#[derive(Clone)]
struct TypeEntry {
  type_id: usize,
  name: String,
  drop: Option<raw::DropFn>,
}

impl State {
  /// The drop of a type, where the plugin registered it.
  fn kind_of(&self, type_id: usize) -> Option<Option<raw::DropFn>> {
    self
      .obj_li
      .iter()
      .find(|entry| entry.type_id == type_id)
      .map(|entry| entry.drop)
  }
}

/// One closure of the context, and its JS function.
struct Closure {
  // What the closure holds, as an address.
  data: usize,
  call: raw::ClosureCall,
  drop: Option<raw::DropFn>,
  dropped: usize,
}

/// A method of a resource type the plugin registered (0308).
#[derive(Clone)]
struct MethodEntry {
  type_id: usize,
  name: String,
  arg_tag_li: Vec<Tag>,
  ret_tag: Tag,
  entry: raw::Entry,
}

/// A function of the page the host kept for a channel (0308).
struct FakeChannel {
  id: u64,
  /// The word of the closure the function names.
  value: raw::Value,
  closed: bool,
}

/// One call of a channel the host has not run yet, and the descriptor of the
/// plugin it took. The descriptor is kept as the fields the host reads, so the
/// state of the tests stays `Send`.
struct FakeChannelCall {
  id: u64,
  data: usize,
  run: Option<raw::ChannelRun>,
  drop: Option<raw::DropFn>,
  waker: raw::Waker,
  // The call ran, or a drop of the channel dropped its descriptor.
  done: bool,
}

/// What a call threw, as the host of the tests keeps it.
#[derive(Clone, Debug, PartialEq, Eq)]
struct Thrown {
  kind: raw::ErrKind,
  message: String,
  class: String,
  code: Option<i32>,
}

/// The state of the host: the values it made, the keys it interned, the bytes
/// it keeps for the slots of the call, what the last call threw, and the handles
/// of 0304.
#[derive(Default)]
struct State {
  value_li: Vec<Option<Value>>,
  key_li: Vec<String>,
  retain_li: Vec<Box<str>>,
  thrown: Option<Thrown>,
  registered: Vec<String>,
  // The resource types the plugin registered, in order.
  obj_li: Vec<TypeEntry>,
  // The resources the host holds, by slot.
  res_li: Vec<Held>,
  // The private slots of the objects: (object, key) -> value.
  private_li: BTreeMap<((u8, usize), u32), Value>,
  // The values the plugin keeps, by slot.
  handle_li: Vec<Kept>,
  free_li: Vec<usize>,
  // The borrows of the call under way: the slot and whether it is exclusive.
  borrow_li: Vec<(usize, bool)>,
  // The closures of the context.
  closure_li: Vec<Option<Closure>>,
  // The bytes of the resources in the accounting of V8.
  accounted: usize,
  // Whether V8 collected the values of the weak handles.
  collected: bool,
  // The buffers of the context, the allocations waiting for a commit, and the
  // pins of the values of JS (0305).
  buf_li: Vec<HostBuf>,
  pending_li: Vec<Allocation>,
  pin_li: Vec<Option<usize>>,
  // The commits, the aborts and the unpins the host made, and the switch that
  // refuses a commit for the test of a value that stays with the plugin.
  commit_calls: usize,
  abort_calls: usize,
  unpin_calls: usize,
  buf_new_calls: usize,
  refuse_commit: bool,
  // The allocation the test refuses, and the life of the bytes of the context.
  refuse_alloc: bool,
  refuse_spawn: bool,
  live: Option<usize>,
  // The futures the host polls (0306), the waker ids they were woken with, and
  // the work of the pool it started.
  future_li: Vec<Option<FakeFuture>>,
  next_future_id: u64,
  wake_li: Vec<u64>,
  future_polls: usize,
  future_drops: usize,
  spawn_calls: usize,
  thread_li: Vec<JoinHandle<()>>,
  // The window group (1302): the calls the UI thread completes, the tasks it
  // runs, and the subscriptions of the context.
  call_li: Vec<Option<FakeCall>>,
  next_call_id: u64,
  ui_li: Vec<FakeUi>,
  sub_li: Vec<Option<FakeSub>>,
  next_sub_id: u64,
  // What the window operations did, and the answer the next one refuses with.
  op_li: Vec<String>,
  next_error: Option<raw::Status>,
  cap_bits: u32,
  // The text of the title bar the text operations wrote, and what `window_set`
  // was given (1303).
  title: String,
  set_bounds: (i32, i32, i32, i32),
  set_shape: (u32, u32),
  // What the last `window_create` ask named (1303).
  create_mode: raw::Mode,
  create_show: i32,
  create_center: i32,
  create_parent: i64,
  // The callbacks and the channels (0308): the methods of the resource types,
  // the functions of the page and the channels of the context.
  method_li: Vec<MethodEntry>,
  channel_li: Vec<FakeChannel>,
  channel_call_li: Vec<FakeChannelCall>,
  next_channel_id: u64,
  // What the last value call did: the receiver and the count of the calls.
  last_this: Option<Value>,
  value_calls: usize,
  // A plugin entry a value call runs in place of the closure, with the word of
  // its receiver: the reentry of a callback into the plugin (0308).
  value_call_override: Option<(raw::Entry, raw::Value)>,
  // The descriptors of the channels the host dropped, exactly once each.
  desc_drops: usize,
  // The switch of a host that refuses a channel call without taking it.
  refuse_channel_call: bool,
  // The kind of the caller the host fills, `CALLER_PAGE` unless a test names
  // another one.
  caller_kind: raw::CallerKind,
}

fn state() -> &'static Mutex<State> {
  static STATE: OnceLock<Mutex<State>> = OnceLock::new();
  STATE.get_or_init(|| {
    Mutex::new(State {
      caller_kind: raw::CALLER_PAGE,
      ..State::default()
    })
  })
}

/// The state of the host. A test that fails inside the lock poisons it, and the
/// tests of one process go on with what is there: the state of the host is the
/// one of the process, not of a test.
fn lock_state() -> MutexGuard<'static, State> {
  state().lock().unwrap_or_else(|poison| poison.into_inner())
}

/// A test of the file runs alone: the state of the host is one for the process.
fn serial() -> MutexGuard<'static, ()> {
  static TEST: Mutex<()> = Mutex::new(());
  TEST.lock().unwrap_or_else(|poison| poison.into_inner())
}

fn value_of(word: raw::Value) -> Option<Value> {
  let state = lock_state();
  let at = word.checked_sub(1)?;
  state.value_li.get(at).cloned().flatten()
}

fn push(value: Value) -> raw::Value {
  let mut state = lock_state();
  state.value_li.push(Some(value));
  state.value_li.len()
}

// The host calls, in the order of the table of the ABI.

unsafe extern "C" fn add_fn(_host: *const Host, desc: *const raw::FnDesc) -> raw::Status {
  let name = unsafe { CStr::from_ptr((*desc).name) };
  lock_state()
    .registered
    .push(name.to_string_lossy().into_owned());
  raw::OK
}

unsafe extern "C" fn add_obj(_host: *const Host, desc: *const raw::ObjDesc) -> raw::Status {
  let desc = unsafe { &*desc };
  let name = unsafe { CStr::from_ptr(desc.type_name) };
  let mut locked = lock_state();
  if locked.kind_of(desc.type_id as usize).is_some() {
    return raw::ERR_ARG;
  }
  locked.obj_li.push(TypeEntry {
    type_id: desc.type_id as usize,
    name: name.to_string_lossy().into_owned(),
    drop: desc.drop,
  });
  raw::OK
}

unsafe extern "C" fn key_intern(_env: *mut Env, key: *const c_char, len: usize) -> u32 {
  let bytes = unsafe { slice::from_raw_parts(key.cast::<u8>(), len) };
  let text = String::from_utf8_lossy(bytes).into_owned();
  let mut state = lock_state();
  if let Some(at) = state.key_li.iter().position(|key| *key == text) {
    return u32::try_from(at).expect("a short table") + 1;
  }
  state.key_li.push(text);
  u32::try_from(state.key_li.len()).expect("a short table")
}

unsafe extern "C" fn obj_new(_env: *mut Env) -> raw::Value {
  push(Value::Obj(BTreeMap::new()))
}

unsafe extern "C" fn obj_get(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  tag: Tag,
  out: *mut Slot,
) -> raw::Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  let Some(value) = value_of(obj) else {
    return raw::ERR_ARG;
  };
  let key_text = {
    let state = lock_state();
    state
      .key_li
      .get(usize::try_from(key).expect("a key").saturating_sub(1))
      .cloned()
  };
  match value {
    // An array owns `length` and its elements; the named properties are none
    // of the fake host's business.
    Value::Arr(items) => {
      if key_text.as_deref() == Some("length") {
        let len = u32::try_from(items.len()).expect("a short array");
        to_slot(&Value::U32(len), raw::TAG_U32, out);
      }
      raw::OK
    }
    Value::Obj(map) => {
      let Some(value) = map.get(&key) else {
        return raw::OK;
      };
      to_slot(value, tag, out);
      raw::OK
    }
    _ => raw::ERR_ARG,
  }
}

unsafe extern "C" fn obj_set(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  value: *const Slot,
) -> raw::Status {
  let value = from_slot(unsafe { &*value });
  let mut state = lock_state();
  let Some(Some(Value::Obj(map))) = state.value_li.get_mut(obj.saturating_sub(1)) else {
    return raw::ERR_ARG;
  };
  map.insert(key, value);
  raw::OK
}

unsafe extern "C" fn arr_new(_env: *mut Env, len: u32) -> raw::Value {
  push(Value::Arr(vec![
    None;
    usize::try_from(len).expect("a length")
  ]))
}

unsafe extern "C" fn arr_get(
  _env: *mut Env,
  arr: raw::Value,
  at: u32,
  tag: Tag,
  out: *mut Slot,
) -> raw::Status {
  let out = unsafe { &mut *out };
  *out = none_slot();
  let Some(Value::Arr(items)) = value_of(arr) else {
    return raw::ERR_ARG;
  };
  let Some(Some(value)) = items.get(usize::try_from(at).expect("an index")) else {
    return raw::OK;
  };
  to_slot(value, tag, out);
  raw::OK
}

unsafe extern "C" fn arr_set(
  _env: *mut Env,
  arr: raw::Value,
  at: u32,
  value: *const Slot,
) -> raw::Status {
  let value = from_slot(unsafe { &*value });
  let mut state = lock_state();
  let Some(Some(Value::Arr(items))) = state.value_li.get_mut(arr.saturating_sub(1)) else {
    return raw::ERR_ARG;
  };
  let at = usize::try_from(at).expect("an index");
  if items.len() <= at {
    items.resize(at + 1, None);
  }
  items[at] = Some(value);
  raw::OK
}

unsafe extern "C" fn throw_error(
  _env: *mut Env,
  kind: raw::ErrKind,
  message: *const c_char,
  message_len: usize,
  class_name: *const c_char,
  class_name_len: usize,
  code: i32,
  has_code: i32,
) {
  let text = |ptr: *const c_char, len: usize| {
    if ptr.is_null() {
      return String::new();
    }
    let bytes = unsafe { slice::from_raw_parts(ptr.cast::<u8>(), len) };
    String::from_utf8_lossy(bytes).into_owned()
  };
  let thrown = Thrown {
    kind,
    message: text(message, message_len),
    class: text(class_name, class_name_len),
    code: (has_code != 0).then_some(code),
  };
  lock_state().thrown = Some(thrown);
}

/// The bytes a handle names: the generation above the slot of the table.
const fn handle_of(at: usize, generation: u32) -> raw::Handle {
  ((generation as u64) << 32) | (at as u64 + 1)
}

/// The slot of a handle, and its generation.
fn slot_of(handle: raw::Handle) -> Option<(usize, u32)> {
  let low = (handle as usize) & 0xffff_ffff;
  if low == 0 {
    return None;
  }
  Some((low - 1, (handle >> 32) as u32))
}

/// The identity of the object a private slot belongs to: the wrapper of a resource
/// is one object however many words of the table name it, and any other value of
/// the fake host is its word.
fn obj_key(word: raw::Value) -> (u8, usize) {
  match value_of(word) {
    Some(Value::Res(at)) => (1, at),
    Some(Value::Fn(at)) => (2, at),
    _ => (0, word),
  }
}

/// The type of a wrapper, where it is a resource of the type.
fn held_of(value: raw::Value, type_id: *const c_void) -> Option<usize> {
  let Some(Value::Res(at)) = value_of(value) else {
    return None;
  };
  let locked = lock_state();
  let held = locked.res_li.get(at)?;
  (held.type_id == type_id as usize).then_some(at)
}

unsafe extern "C" fn own_new(
  _env: *mut Env,
  type_id: *const c_void,
  data: *mut c_void,
  external_size: usize,
  out: *mut Slot,
) -> raw::Status {
  // The bytes of a value are the word of the plugin: past what a resource may
  // report, the host refuses it.
  if external_size > raw::MAX_EXTERNAL_BYTES {
    return raw::ERR_ARG;
  }
  let mut locked = lock_state();
  let Some(kind) = locked.kind_of(type_id as usize) else {
    return raw::ERR_ARG;
  };
  let at = locked.res_li.len();
  locked.res_li.push(Held {
    type_id: type_id as usize,
    ptr: data as usize,
    bytes: external_size,
    drop: kind,
    taken: false,
    shared: 0,
    exclusive: false,
    dropped: 0,
  });
  locked.accounted += external_size;
  locked.value_li.push(Some(Value::Res(at)));
  let word = locked.value_li.len();
  unsafe { *out = value_slot(word) };
  raw::OK
}

unsafe extern "C" fn own_take(
  _env: *mut Env,
  value: raw::Value,
  type_id: *const c_void,
  out: *mut *mut c_void,
) -> raw::Status {
  let Some(at) = held_of(value, type_id) else {
    return raw::ERR_ARG;
  };
  let mut locked = lock_state();
  let held = &mut locked.res_li[at];
  if held.taken {
    return raw::ERR_CLOSED;
  }
  if held.exclusive || held.shared != 0 {
    return raw::ERR_BORROW;
  }
  held.taken = true;
  let bytes = held.bytes;
  let ptr = held.ptr;
  locked.accounted -= bytes;
  unsafe { *out = ptr as *mut c_void };
  raw::OK
}

unsafe extern "C" fn borrow(
  _env: *mut Env,
  value: raw::Value,
  type_id: *const c_void,
  exclusive: i32,
  out: *mut *mut c_void,
) -> raw::Status {
  let Some(at) = held_of(value, type_id) else {
    return raw::ERR_ARG;
  };
  let mut locked = lock_state();
  let held = &mut locked.res_li[at];
  if held.taken {
    return raw::ERR_CLOSED;
  }
  if exclusive != 0 {
    if held.exclusive || held.shared != 0 {
      return raw::ERR_BORROW;
    }
    held.exclusive = true;
  } else {
    if held.exclusive {
      return raw::ERR_BORROW;
    }
    held.shared += 1;
  }
  let ptr = held.ptr;
  locked.borrow_li.push((at, exclusive != 0));
  unsafe { *out = ptr as *mut c_void };
  raw::OK
}

unsafe extern "C" fn attach(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  value: *const Slot,
) -> raw::Status {
  let value = from_slot(unsafe { &*value });
  // The identity of the object before the lock: the key of a wrapper reads the
  // table of the values.
  let object = obj_key(obj);
  lock_state().private_li.insert((object, key), value);
  raw::OK
}

unsafe extern "C" fn attached(
  _env: *mut Env,
  obj: raw::Value,
  key: u32,
  out: *mut Slot,
) -> raw::Status {
  let object = obj_key(obj);
  let value = lock_state().private_li.get(&(object, key)).cloned();
  let slot = match value {
    Some(value) => {
      let word = push(value);
      value_slot(word)
    }
    None => none_slot(),
  };
  unsafe { *out = slot };
  raw::OK
}

unsafe extern "C" fn keep(_env: *mut Env, value: *const Slot) -> raw::Handle {
  let value = from_slot(unsafe { &*value });
  keep_value(value, false)
}

/// One slot of the handle table of the context.
fn keep_value(value: Value, weak: bool) -> raw::Handle {
  let mut locked = lock_state();
  let at = if let Some(at) = locked.free_li.pop() {
    let entry = &mut locked.handle_li[at];
    entry.generation = entry.generation % u32::MAX + 1;
    at
  } else {
    locked.handle_li.push(Kept {
      generation: 1,
      weak,
      value: None,
      used: false,
    });
    locked.handle_li.len() - 1
  };
  let entry = &mut locked.handle_li[at];
  entry.used = true;
  entry.weak = weak;
  entry.value = Some(value);
  handle_of(at, entry.generation)
}

unsafe extern "C" fn kept(_env: *mut Env, handle: raw::Handle, out: *mut Slot) -> raw::Status {
  kept_at(handle, false, out)
}

fn kept_at(handle: raw::Handle, weak: bool, out: *mut Slot) -> raw::Status {
  let Some((at, generation)) = slot_of(handle) else {
    return raw::ERR_CLOSED;
  };
  let value = {
    let locked = lock_state();
    let Some(entry) = locked.handle_li.get(at) else {
      return raw::ERR_CLOSED;
    };
    if !entry.used || entry.weak != weak || entry.generation != generation {
      return raw::ERR_CLOSED;
    }
    if weak && locked.collected {
      None
    } else {
      let Some(value) = entry.value.clone() else {
        return raw::ERR_CLOSED;
      };
      Some(value)
    }
  };
  let slot = match value {
    Some(value) => value_slot(push(value)),
    None => none_slot(),
  };
  unsafe { *out = slot };
  raw::OK
}

unsafe extern "C" fn drop_keep(_env: *mut Env, handle: raw::Handle) {
  drop_at(handle, false);
}

/// Lets a handle go, once: the generation of the slot moves on, so a handle no
/// plugin holds is closed.
fn drop_at(handle: raw::Handle, weak: bool) {
  let Some((at, generation)) = slot_of(handle) else {
    return;
  };
  {
    let mut locked = lock_state();
    let Some(entry) = locked.handle_li.get_mut(at) else {
      return;
    };
    if !entry.used || entry.weak != weak || entry.generation != generation {
      return;
    }
    entry.used = false;
    entry.value = None;
    entry.generation = entry.generation % u32::MAX + 1;
  }
  lock_state().free_li.push(at);
}

unsafe extern "C" fn weak_ref(_env: *mut Env, value: *const Slot) -> raw::Handle {
  let value = from_slot(unsafe { &*value });
  keep_value(value, true)
}

unsafe extern "C" fn weak_get(_env: *mut Env, handle: raw::Handle, out: *mut Slot) -> raw::Status {
  kept_at(handle, true, out)
}

unsafe extern "C" fn drop_weak(_env: *mut Env, handle: raw::Handle) {
  drop_at(handle, true);
}

unsafe extern "C" fn create_fn(
  _env: *mut Env,
  desc: *const raw::ClosureDesc,
  out: *mut Slot,
) -> raw::Status {
  let desc = unsafe { &*desc };
  let Some(call) = desc.call else {
    return raw::ERR_ARG;
  };
  let mut locked = lock_state();
  let at = locked.closure_li.len();
  locked.closure_li.push(Some(Closure {
    data: desc.data as usize,
    call,
    drop: desc.drop,
    dropped: 0,
  }));
  locked.value_li.push(Some(Value::Fn(at)));
  let word = locked.value_li.len();
  unsafe { *out = value_slot(word) };
  raw::OK
}

/// The text the host records as the exception of a call of a function of the
/// page.
fn throw_in_call(kind: raw::ErrKind, message: &str) -> raw::Status {
  lock_state().thrown = Some(Thrown {
    kind,
    message: message.to_owned(),
    class: String::new(),
    code: None,
  });
  raw::THROW
}

/// The text of the exception the host recorded, where the plugin asked for it:
/// the bytes stay with the slot table for the call.
unsafe fn fill_thrown_message(thrown_message: *mut Str) {
  if thrown_message.is_null() {
    return;
  }
  let message = lock_state()
    .thrown
    .as_ref()
    .map(|thrown| thrown.message.clone())
    .unwrap_or_default();
  let text: Box<str> = message.into();
  let (data, len) = (text.as_ptr().cast::<c_char>(), text.len());
  lock_state().retain_li.push(text);
  unsafe {
    *thrown_message = Str { data, len };
  }
}

/// The value a slot of a call of the fake host names.
fn slot_value(slot: &Slot) -> Option<Value> {
  match slot.tag {
    raw::TAG_NONE => Some(Value::None),
    raw::TAG_VALUE | raw::TAG_FN => value_of(unsafe { slot.u.val }),
    _ => Some(from_slot(slot)),
  }
}

/// Calls a function of the page the fake host keeps: the closure of a
/// `Value::Fn`, entered with the slots of the call.
unsafe extern "C" fn value_call(
  env: *mut Env,
  fn_slot: *const Slot,
  recv: *const Slot,
  arg_li: *const Slot,
  argc: u32,
  ret_tag: Tag,
  ret: *mut Slot,
  thrown_message: *mut Str,
) -> raw::Status {
  if fn_slot.is_null() || ret.is_null() || (argc != 0 && arg_li.is_null()) {
    return raw::ERR_ARG;
  }
  if !recv.is_null() {
    let receiver = unsafe { slot_value(&*recv) }.unwrap_or(Value::None);
    lock_state().last_this = Some(receiver);
  }
  let word = unsafe {
    match (*fn_slot).tag {
      raw::TAG_FN | raw::TAG_VALUE => (*fn_slot).u.val,
      _ => return raw::ERR_ARG,
    }
  };
  // The arguments cross as values of the call, as an argument of another type
  // does.
  let mut slot_li = Vec::with_capacity(usize::try_from(argc).unwrap_or(0));
  for at in 0..argc {
    let slot = unsafe { &*arg_li.add(usize::try_from(at).expect("an argument")) };
    let value = slot_value(slot).unwrap_or(Value::None);
    slot_li.push(value_slot(push(value)));
  }
  let Some(Value::Fn(at)) = value_of(word) else {
    return throw_in_call(raw::ERR_KIND_TYPE, "wants function, got value");
  };
  let (call, data) = {
    let locked = lock_state();
    match locked.closure_li.get(at).and_then(Option::as_ref) {
      Some(closure) => (closure.call, closure.data),
      None => return throw_in_call(raw::ERR_KIND_TYPE, "the function is closed"),
    }
  };
  // The callback of a test that calls the plugin again, with the receiver of
  // the outer call: the borrows of the call under way are still held.
  let mut state = lock_state();
  state.value_calls += 1;
  let override_target = state.value_call_override;
  drop(state);
  if let Some((entry, receiver)) = override_target {
    let mut nested_li = vec![res_slot(receiver)];
    nested_li.extend(slot_li.iter().copied());
    let mut nested_ret = none_slot();
    let nested_argc = u32::try_from(nested_li.len()).expect("a short list");
    // SAFETY: the slots are of this call, and the entry is the one of the
    // plugin.
    let status = unsafe { entry(env, nested_li.as_ptr(), nested_argc, &mut nested_ret) };
    if status != raw::OK {
      unsafe { fill_thrown_message(thrown_message) };
      return status;
    }
    let value = from_slot(&nested_ret);
    let mut out = none_slot();
    to_slot(&value, ret_tag, &mut out);
    unsafe { *ret = out };
    return raw::OK;
  }
  let mut closure_ret = none_slot();
  let status = unsafe {
    call(
      env,
      data as *mut c_void,
      slot_li.as_ptr(),
      argc,
      &mut closure_ret,
    )
  };
  if status != raw::OK {
    unsafe { fill_thrown_message(thrown_message) };
    return status;
  }
  // The answer of the closure goes back as the tag the plugin asked for. An
  // undefined answer leaves the slot empty and answers OK, as the host of a
  // page does: the plugin's type decides whether nothing is a value.
  let value = from_slot(&closure_ret);
  let mut out = none_slot();
  to_slot(&value, ret_tag, &mut out);
  unsafe { *ret = out };
  raw::OK
}

/// The entry a value call of the tests runs in place of the closure, and the
/// receiver it gets: a callback that calls the plugin again while a borrow of
/// the plugin is alive.
fn set_value_call_override(entry: raw::Entry, receiver: raw::Value) {
  load_state_mut().value_call_override = Some((entry, receiver));
}

/// Clears the override of the value calls.
fn clear_value_call_override() {
  load_state_mut().value_call_override = None;
}

/// The state of the host, for a write that needs no other field.
fn load_state_mut() -> MutexGuard<'static, State> {
  lock_state()
}

/// The channel a function of the page is kept by, where the context holds one.
fn channel_of(state: &State, id: u64) -> Option<usize> {
  state.channel_li.iter().position(|channel| channel.id == id)
}

unsafe extern "C" fn channel_new(
  _env: *mut Env,
  fn_slot: *const Slot,
  out_id: *mut u64,
) -> raw::Status {
  if fn_slot.is_null() || out_id.is_null() {
    return raw::ERR_ARG;
  }
  let slot = unsafe { &*fn_slot };
  let word = match slot.tag {
    raw::TAG_FN | raw::TAG_VALUE => unsafe { slot.u.val },
    _ => return raw::ERR_ARG,
  };
  if !matches!(value_of(word), Some(Value::Fn(_))) {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  state.next_channel_id += 1;
  let id = state.next_channel_id;
  state.channel_li.push(FakeChannel {
    id,
    value: word,
    closed: false,
  });
  unsafe { *out_id = id };
  raw::OK
}

/// Takes one call of a channel the way the sequence of the context would.
fn post_channel(id: u64, desc: *const raw::ChannelDesc, waker: raw::Waker) -> raw::Status {
  if desc.is_null() {
    return raw::ERR_ARG;
  }
  let desc = unsafe { *desc };
  if desc.run.is_none() || desc.drop.is_none() {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  // The switch of the test: a host that refuses the call and takes no
  // descriptor.
  if state.refuse_channel_call {
    return raw::ERR_STATE;
  }
  match channel_of(&state, id) {
    Some(at) if !state.channel_li[at].closed => {}
    _ => return raw::ERR_CLOSED,
  }
  state.channel_call_li.push(FakeChannelCall {
    id,
    data: desc.data as usize,
    run: desc.run,
    drop: desc.drop,
    waker,
    done: false,
  });
  raw::OK
}

unsafe extern "C" fn channel_call(
  id: u64,
  desc: *const raw::ChannelDesc,
  waker: raw::Waker,
) -> raw::Status {
  post_channel(id, desc, waker)
}

unsafe extern "C" fn channel_emit(id: u64, desc: *const raw::ChannelDesc) -> raw::Status {
  post_channel(id, desc, raw::Waker { ctx: 0, wake: None })
}

unsafe extern "C" fn channel_drop(id: u64) {
  let mut to_drop = Vec::new();
  {
    let mut state = lock_state();
    for channel in &mut state.channel_li {
      if channel.id == id {
        channel.closed = true;
      }
    }
    for call in &mut state.channel_call_li {
      if call.id == id && !call.done {
        call.done = true;
        to_drop.push((call.data, call.drop));
      }
    }
  }
  // The descriptor of a call that did not run drops once, outside the lock.
  for (data, drop) in to_drop {
    if let Some(drop) = drop {
      unsafe { drop(data as *mut c_void) };
    }
    lock_state().desc_drops += 1;
  }
}

/// The calls of the channels of the tests the host has not run yet.
fn channel_call_count() -> usize {
  lock_state()
    .channel_call_li
    .iter()
    .filter(|call| !call.done)
    .count()
}

/// Runs the calls of the channels the way the sequence of the context would:
/// the run, the drop of the descriptor, then the wake.
fn run_channel_calls() {
  let calls: Vec<FakeChannelCall> = {
    let mut state = lock_state();
    let mut calls = Vec::new();
    for call in &mut state.channel_call_li {
      if !call.done {
        call.done = true;
        calls.push(FakeChannelCall {
          id: call.id,
          data: call.data,
          run: call.run,
          drop: call.drop,
          waker: call.waker,
          done: false,
        });
      }
    }
    calls
  };
  for call in calls {
    let value = {
      let state = lock_state();
      state
        .channel_li
        .iter()
        .find(|channel| channel.id == call.id && !channel.closed)
        .map(|channel| channel.value)
    };
    if let (Some(value), Some(run)) = (value, call.run) {
      unsafe { run(env(), value, call.data as *mut c_void) };
    }
    if let Some(drop) = call.drop {
      unsafe { drop(call.data as *mut c_void) };
    }
    lock_state().desc_drops += 1;
    if let Some(wake) = call.waker.wake {
      unsafe { wake(call.waker.ctx) };
    }
  }
}

/// The descriptors of the channels the host dropped, the run or a cancel.
fn desc_drops() -> usize {
  lock_state().desc_drops
}

/// Closes every channel of the fake context, as the close of a context does.
fn close_channels() {
  let id_li: Vec<u64> = lock_state()
    .channel_li
    .iter()
    .filter(|channel| !channel.closed)
    .map(|channel| channel.id)
    .collect();
  for id in id_li {
    unsafe { channel_drop(id) };
  }
}

unsafe extern "C" fn add_method(
  _host: *const Host,
  type_id: *const c_void,
  desc: *const raw::FnDesc,
) -> raw::Status {
  let desc = unsafe { &*desc };
  let mut state = lock_state();
  if state.kind_of(type_id as usize).is_none() {
    return raw::ERR_ARG;
  }
  let name = unsafe { CStr::from_ptr(desc.name) }
    .to_string_lossy()
    .into_owned();
  if state
    .method_li
    .iter()
    .any(|method| method.type_id == type_id as usize && method.name == name)
  {
    return raw::ERR_ARG;
  }
  let Some(entry) = desc.entry else {
    return raw::ERR_ARG;
  };
  let arg_tag_li = (0..desc.argc)
    .map(|at| unsafe {
      *desc
        .arg_tag_li
        .add(usize::try_from(at).expect("an argument"))
    })
    .collect();
  state.method_li.push(MethodEntry {
    type_id: type_id as usize,
    name,
    arg_tag_li,
    ret_tag: desc.ret_tag,
    entry,
  });
  raw::OK
}

/// The token of an allocation: the generation above the slot of the table.
const fn alloc_token(at: usize, generation: u32) -> u64 {
  ((generation as u64) << 32) | (at as u64 + 1)
}

/// The slot of an allocation token, and its generation.
fn alloc_of(token: u64) -> Option<(usize, u32)> {
  let low = (token as usize) & 0xffff_ffff;
  if low == 0 {
    return None;
  }
  Some((low - 1, (token >> 32) as u32))
}

/// The bytes of a buffer of the table, null for an empty one.
fn buf_bytes(buf: &HostBuf) -> (*const u8, usize) {
  if buf.bytes.is_empty() {
    (ptr::null(), 0)
  } else {
    (buf.bytes.as_ptr(), buf.bytes.len())
  }
}

unsafe extern "C" fn buf_alloc(
  _env: *mut Env,
  len: usize,
  data: *mut *mut u8,
  token: *mut u64,
) -> raw::Status {
  if data.is_null() || token.is_null() {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  // The switch of the test: an allocation the host refuses.
  if state.refuse_alloc {
    return raw::ERR_ARG;
  }
  let at = match state.pending_li.iter().position(|entry| !entry.used) {
    Some(at) => at,
    None => {
      state.pending_li.push(Allocation {
        used: false,
        generation: 1,
        bytes: Vec::new(),
      });
      state.pending_li.len() - 1
    }
  };
  let entry = &mut state.pending_li[at];
  entry.used = true;
  entry.bytes = vec![0u8; len];
  let first = if entry.bytes.is_empty() {
    ptr::null_mut()
  } else {
    entry.bytes.as_mut_ptr()
  };
  let id = alloc_token(at, entry.generation);
  unsafe {
    *data = first;
    *token = id;
  }
  raw::OK
}

unsafe extern "C" fn buf_commit(
  _env: *mut Env,
  token: u64,
  len: usize,
  out: *mut Slot,
) -> raw::Status {
  if out.is_null() {
    return raw::ERR_ARG;
  }
  let Some((at, generation)) = alloc_of(token) else {
    return raw::ERR_ARG;
  };
  let mut state = lock_state();
  // The switch of the test: a commit the host refuses leaves the allocation
  // with the plugin.
  if state.refuse_commit {
    return raw::ERR_ARG;
  }
  let Some(entry) = state.pending_li.get_mut(at) else {
    return raw::ERR_ARG;
  };
  // The commit wraps exactly the allocated bytes: a shorter one would expose
  // more of the ArrayBuffer than the plugin filled.
  if !entry.used || entry.generation != generation || len != entry.bytes.len() {
    return raw::ERR_ARG;
  }
  let mut bytes = take(&mut entry.bytes);
  bytes.truncate(len);
  entry.used = false;
  entry.generation = entry.generation.wrapping_add(1);
  // The bytes become a value of JS: the host frees them once no value holds
  // the buffer.
  state.commit_calls += 1;
  let at = state.buf_li.len();
  state.buf_li.push(HostBuf {
    bytes,
    shared: false,
    detached: false,
    immutable: false,
    resizable: false,
    pins: 0,
  });
  state.value_li.push(Some(Value::Buf(at)));
  let word = state.value_li.len();
  unsafe { *out = value_slot(word) };
  raw::OK
}

unsafe extern "C" fn buf_abort(_env: *mut Env, token: u64) {
  let Some((at, generation)) = alloc_of(token) else {
    return;
  };
  let mut state = lock_state();
  let Some(entry) = state.pending_li.get_mut(at) else {
    return;
  };
  if !entry.used || entry.generation != generation {
    return;
  }
  entry.used = false;
  entry.bytes = Vec::new();
  entry.generation = entry.generation.wrapping_add(1);
  state.abort_calls += 1;
}

unsafe extern "C" fn buf_new(
  _env: *mut Env,
  data: *const u8,
  len: usize,
  out: *mut Slot,
) -> raw::Status {
  if out.is_null() || (data.is_null() && len != 0) {
    return raw::ERR_ARG;
  }
  let bytes = if len == 0 {
    Vec::new()
  } else {
    // One copy, as the real host makes it.
    unsafe { slice::from_raw_parts(data, len) }.to_vec()
  };
  let mut state = lock_state();
  state.buf_new_calls += 1;
  let at = state.buf_li.len();
  state.buf_li.push(HostBuf {
    bytes,
    shared: false,
    detached: false,
    immutable: false,
    resizable: false,
    pins: 0,
  });
  state.value_li.push(Some(Value::Buf(at)));
  let word = state.value_li.len();
  unsafe { *out = value_slot(word) };
  raw::OK
}

unsafe extern "C" fn buf_pin(
  _env: *mut Env,
  value: raw::Value,
  data: *mut *const u8,
  len: *mut usize,
  pin: *mut raw::BufPin,
) -> raw::Status {
  if data.is_null() || len.is_null() || pin.is_null() {
    return raw::ERR_ARG;
  }
  let Some(Value::Buf(at)) = value_of(value) else {
    return raw::ERR_ARG;
  };
  let mut state = lock_state();
  let Some(buf) = state.buf_li.get(at) else {
    return raw::ERR_ARG;
  };
  if buf.shared || buf.detached || buf.immutable || buf.resizable {
    return raw::ERR_ARG;
  }
  let (first, size) = buf_bytes(buf);
  if let Some(buf) = state.buf_li.get_mut(at) {
    buf.pins += 1;
  }
  state.pin_li.push(Some(at));
  let id = state.pin_li.len() as u64;
  unsafe {
    *data = first;
    *len = size;
    *pin = id;
  }
  raw::OK
}

unsafe extern "C" fn buf_unpin(_env: *mut Env, pin: raw::BufPin) {
  let mut state = lock_state();
  let Some(at) = (pin as usize).checked_sub(1) else {
    return;
  };
  let Some(entry) = state.pin_li.get_mut(at) else {
    return;
  };
  if let Some(buf_at) = entry.take() {
    if let Some(buf) = state.buf_li.get_mut(buf_at) {
      buf.pins = buf.pins.saturating_sub(1);
    }
    state.unpin_calls += 1;
  }
}

/// The life of the bytes of the context, as the plugin holds it (0305).
unsafe extern "C" fn buf_live(_env: *mut Env) -> *mut raw::BufLive {
  let state = lock_state();
  let Some(live) = state.live else {
    return ptr::null_mut();
  };
  // SAFETY: the block is the one the host of the tests made, and it lives until
  // the last reference goes.
  let block = unsafe { &*(live as *const FakeLive) };
  block.refs.fetch_add(1, Ordering::SeqCst);
  live as *mut raw::BufLive
}

unsafe extern "C" fn buf_live_release(live: *mut raw::BufLive) {
  if live.is_null() {
    return;
  }
  // SAFETY: the block is the one `buf_live` handed over, and this releases one
  // reference to it.
  let block = unsafe { &*(live as *const FakeLive) };
  if block.refs.fetch_sub(1, Ordering::SeqCst) == 1 {
    // SAFETY: no reference is left, and the block came from `Box::into_raw`.
    unsafe { drop(Box::from_raw(live as *mut FakeLive)) };
  }
}

unsafe extern "C" fn buf_live_alive(live: *const raw::BufLive) -> i32 {
  if live.is_null() {
    return 0;
  }
  // SAFETY: the block is the one `buf_live` handed over, and the flag is read
  // as long as the caller holds a reference.
  let block = unsafe { &*(live as *const FakeLive) };
  i32::from(block.alive.load(Ordering::SeqCst))
}

/// The wake of a future of the plugin (0306): the id of the future waits in the
/// list the test drains, as the host posts one poll of it.
unsafe extern "C" fn wake_waker(ctx: u64) {
  lock_state().wake_li.push(ctx);
}

/// The work of the plugin on a thread of the pool: the thread of the test runs
/// it and then drops it, as the host does, and the test joins it.
unsafe extern "C" fn spawn_blocking(_env: *mut Env, desc: *const raw::BlockingDesc) -> raw::Status {
  if desc.is_null() {
    return raw::ERR_ARG;
  }
  // SAFETY: the plugin hands the descriptor for the call, and the data lives
  // until the drop the thread runs.
  let desc = unsafe { *desc };
  let (run, drop, data) = (desc.run, desc.drop, desc.data as usize);
  let mut state = lock_state();
  state.spawn_calls += 1;
  // The switch of the test: a host that refuses the work, which leaves the
  // block and the closure with the plugin.
  if state.refuse_spawn {
    return raw::ERR_ARG;
  }
  let handle = spawn(move || {
    let data = data as *mut c_void;
    if let Some(run) = run {
      // SAFETY: the host runs the work of the plugin once, on this thread.
      unsafe { run(data) };
    }
    if let Some(drop) = drop {
      // SAFETY: the host drops the block of the plugin once, after the work.
      unsafe { drop(data) };
    }
  });
  state.thread_li.push(handle);
  raw::OK
}

/// One window call the fake host holds: the operation, the waker of the poll,
/// and the result the UI thread writes.
struct FakeCall {
  id: u64,
  state: CallState,
  waker: Option<raw::Waker>,
  result: FakeResult,
  // The task of `ui_post` that waits in `ui_li`, where the call has one.
  ui: usize,
}

enum CallState {
  Pending,
  Done,
  Cancelled,
}

/// One task the plugin posted for the UI thread.
struct FakeUi {
  token: u64,
  run: Option<raw::UiRun>,
  drop: Option<raw::DropFn>,
  data: usize,
  cancelled: bool,
}

/// One subscription of the context, with the callback and the data the host
/// drops once.
struct FakeSub {
  id: u64,
  cb: Option<raw::EventCb>,
  data: usize,
  drop: Option<raw::DropFn>,
  dropped: usize,
  active: bool,
}

/// What a call of the fake host answers, as plain values: the record of the
/// host is shared between its thread and the test thread.
#[derive(Clone)]
struct FakeResult {
  status: raw::Status,
  code: i32,
  window_id: i64,
  width: i32,
  height: i32,
  message: String,
}

/// A result that names nothing, as the fake host answers one.
fn empty_result() -> FakeResult {
  FakeResult {
    status: raw::OK,
    code: 0,
    window_id: 0,
    width: 0,
    height: 0,
    message: String::new(),
  }
}

/// The slot of a result, as `call_take` writes it.
fn result_slot(result: &FakeResult) -> raw::CallResult {
  raw::CallResult {
    abi_version: raw::ABI_VERSION,
    struct_size: size_of::<raw::CallResult>() as u32,
    status: result.status,
    code: result.code,
    window_id: result.window_id,
    generation: 1,
    cap: 0,
    subscription: 0,
    state: raw::WindowState {
      bounds: raw::Rect {
        x: 0,
        y: 0,
        width: result.width,
        height: result.height,
      },
      show: raw::SHOW_NORMAL,
      on_top: 0,
      focused: 0,
    },
    message: raw::Str {
      data: ptr::null(),
      len: 0,
    },
  }
}

thread_local! {
  /// The message of the result `call_take` answered last, alive until the next
  /// take on this thread: the slot of the result borrows its bytes.
  static CALL_MESSAGE: RefCell<String> =
    const { RefCell::new(String::new()) };
}

/// The identity of the caller of the tests.
const CALLER_ORIGIN: &[u8] = b"https://test";

fn fake_caller() -> raw::Caller {
  raw::Caller {
    abi_version: raw::ABI_VERSION,
    struct_size: size_of::<raw::Caller>() as u32,
    kind: lock_state().caller_kind,
    window_id: 1,
    context: 7,
    token_hi: 11,
    token_lo: 12,
    origin: raw::Str {
      data: CALLER_ORIGIN.as_ptr().cast(),
      len: CALLER_ORIGIN.len(),
    },
  }
}

fn waker_of(call: *const raw::Call) -> raw::Waker {
  if call.is_null() {
    return raw::Waker { ctx: 0, wake: None };
  }
  // SAFETY: the pointer is the call descriptor the plugin handed over.
  unsafe { (*call).waker }
}

/// Holds the waker of an operation and answers its token: the UI thread of the
/// tests completes it later.
fn start_op(op: &str, waker: raw::Waker) -> Result<u64, raw::Status> {
  let mut state = lock_state();
  if let Some(status) = state.next_error.take() {
    return Err(status);
  }
  state.next_call_id += 1;
  let id = state.next_call_id;
  state.op_li.push(op.to_owned());
  state.call_li.push(Some(FakeCall {
    id,
    state: CallState::Pending,
    waker: Some(waker),
    result: empty_result(),
    ui: usize::MAX,
  }));
  Ok(id)
}

unsafe extern "C" fn caller_get(_env: *mut Env, out: *mut raw::Caller) -> raw::Status {
  if out.is_null() {
    return raw::ERR_ARG;
  }
  unsafe { *out = fake_caller() };
  raw::OK
}

unsafe extern "C" fn window_cap(_env: *mut Env, out: *mut u32) -> raw::Status {
  if out.is_null() {
    return raw::ERR_ARG;
  }
  unsafe { *out = lock_state().cap_bits };
  raw::OK
}

unsafe extern "C" fn window_create(
  _env: *mut Env,
  _caller: *const raw::Caller,
  options: *const raw::WindowOptions,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  if out_token.is_null() {
    return raw::ERR_ARG;
  }
  // What the ask of the test named, for the test to read back.
  if !options.is_null() {
    // SAFETY: the plugin lends the options for the call.
    let ask = unsafe { *options };
    let mut state = lock_state();
    state.create_mode = ask.mode;
    state.create_show = ask.show;
    state.create_center = ask.center;
    state.create_parent = ask.parent;
  }
  match start_op("create", waker_of(call)) {
    Ok(token) => {
      // The UI thread of the tests names window 5 for every window it makes.
      let at = lock_state()
        .call_li
        .iter()
        .rposition(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
        .expect("the call of the test");
      lock_state().call_li[at]
        .as_mut()
        .expect("the call")
        .result
        .window_id = 5;
      unsafe { *out_token = token };
      raw::OK
    }
    Err(status) => status,
  }
}

/// The operations of a window that take no value but the id.
fn window_op(op: &str, call: *const raw::Call, out_token: *mut raw::CallToken) -> raw::Status {
  if out_token.is_null() {
    return raw::ERR_ARG;
  }
  match start_op(op, waker_of(call)) {
    Ok(token) => {
      unsafe { *out_token = token };
      raw::OK
    }
    Err(status) => status,
  }
}

unsafe extern "C" fn window_close(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("close", call, out_token)
}

unsafe extern "C" fn window_show(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("show", call, out_token)
}

unsafe extern "C" fn window_hide(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("hide", call, out_token)
}

unsafe extern "C" fn window_bounds_get(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  let status = window_op("bounds_get", call, out_token);
  if status == raw::OK {
    let token = unsafe { *out_token };
    let at = lock_state()
      .call_li
      .iter()
      .rposition(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
      .expect("the call of the test");
    let mut state = lock_state();
    let result = &mut state.call_li[at].as_mut().expect("the call").result;
    result.width = 800;
    result.height = 600;
  }
  status
}

unsafe extern "C" fn window_bounds_set(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  _bounds: *const raw::Rect,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("bounds_set", call, out_token)
}

unsafe extern "C" fn window_move(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  _x: i32,
  _y: i32,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("move", call, out_token)
}

unsafe extern "C" fn window_drag(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("drag", call, out_token)
}

unsafe extern "C" fn window_ignore_mouse(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  _ignore: i32,
  _forward: i32,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("ignore_mouse", call, out_token)
}

unsafe extern "C" fn window_shape_set(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  _shape: u32,
  _shape_have: u32,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("shape_set", call, out_token)
}

// The window operations of 1303. The text operations keep the text the plugin
// sent, and `title_get` answers it back as the message of the result.
unsafe extern "C" fn window_title_get(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  let status = window_op("title_get", call, out_token);
  if status == raw::OK {
    let token = unsafe { *out_token };
    let mut state = lock_state();
    let at = state
      .call_li
      .iter()
      .rposition(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
      .expect("the call of the test");
    let text = state.title.clone();
    let result = &mut state.call_li[at].as_mut().expect("the call").result;
    result.message = text;
  }
  status
}

unsafe extern "C" fn window_title_set(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  title: raw::Str,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  // SAFETY: the plugin lends the bytes of the text for the call.
  let text = if title.data.is_null() {
    String::new()
  } else {
    let bytes = unsafe { from_raw_parts(title.data.cast::<u8>(), title.len) };
    String::from_utf8_lossy(bytes).into_owned()
  };
  lock_state().title = text;
  window_op("title_set", call, out_token)
}

unsafe extern "C" fn window_focus(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("focus", call, out_token)
}

unsafe extern "C" fn window_minimize(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("minimize", call, out_token)
}

unsafe extern "C" fn window_maximize(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("maximize", call, out_token)
}

unsafe extern "C" fn window_restore(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  window_op("restore", call, out_token)
}

unsafe extern "C" fn window_set(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  bounds: *const raw::Rect,
  title: *const raw::Str,
  shape: u32,
  shape_have: u32,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  let mut state = lock_state();
  state.set_shape = (shape, shape_have);
  if !bounds.is_null() {
    // SAFETY: the plugin lends the rectangle for the call.
    let rect = unsafe { *bounds };
    state.set_bounds = (rect.x, rect.y, rect.width, rect.height);
  } else {
    state.set_bounds = (0, 0, 0, 0);
  }
  if !title.is_null() {
    // SAFETY: the plugin lends the bytes of the text for the call.
    let text = unsafe { *title };
    if !text.data.is_null() {
      let bytes = unsafe { from_raw_parts(text.data.cast::<u8>(), text.len) };
      state.title = String::from_utf8_lossy(bytes).into_owned();
    }
  }
  drop(state);
  window_op("set", call, out_token)
}

unsafe extern "C" fn window_on(
  _env: *mut Env,
  _caller: *const raw::Caller,
  _window_id: i64,
  _kind_mask: u32,
  cb: Option<raw::EventCb>,
  data: *mut c_void,
  drop: Option<raw::DropFn>,
  _call: *const raw::Call,
  out_subscription: *mut u64,
  _out_token: *mut raw::CallToken,
) -> raw::Status {
  if out_subscription.is_null() {
    return raw::ERR_ARG;
  }
  let mut state = lock_state();
  // The switch of the test: a subscription the UI thread refuses, whose data
  // stays with the plugin.
  if let Some(status) = state.next_error.take() {
    return status;
  }
  state.next_sub_id += 1;
  let id = state.next_sub_id;
  state.sub_li.push(Some(FakeSub {
    id,
    cb,
    data: data as usize,
    drop,
    dropped: 0,
    active: true,
  }));
  unsafe { *out_subscription = id };
  raw::OK
}

unsafe extern "C" fn window_off(
  _env: *mut Env,
  _caller: *const raw::Caller,
  subscription: u64,
) -> raw::Status {
  let mut state = lock_state();
  // The switch of the test: an unsubscribe the UI thread refuses.
  if let Some(status) = state.next_error.take() {
    return status;
  }
  drop(state);
  drop_subscription(subscription);
  raw::OK
}

unsafe extern "C" fn ui_post(
  _env: *mut Env,
  _caller: *const raw::Caller,
  task: *const raw::UiTask,
  call: *const raw::Call,
  out_token: *mut raw::CallToken,
) -> raw::Status {
  if task.is_null() || out_token.is_null() {
    return raw::ERR_ARG;
  }
  // SAFETY: the plugin hands the task over for the call.
  let task = unsafe { *task };
  let token = match start_op("ui_post", waker_of(call)) {
    Ok(token) => token,
    Err(status) => return status,
  };
  let mut state = lock_state();
  let ui = state.ui_li.len();
  state.ui_li.push(FakeUi {
    token,
    run: task.run,
    drop: task.drop,
    data: task.data as usize,
    cancelled: false,
  });
  let at = state
    .call_li
    .iter()
    .rposition(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
    .expect("the call of the test");
  state.call_li[at].as_mut().expect("the call").ui = ui;
  unsafe { *out_token = token };
  raw::OK
}

unsafe extern "C" fn call_take(
  _env: *mut Env,
  token: raw::CallToken,
  out: *mut raw::CallResult,
) -> raw::Status {
  if out.is_null() {
    return raw::ERR_ARG;
  }
  let result = {
    let mut state = lock_state();
    let Some(at) = state
      .call_li
      .iter()
      .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
    else {
      return raw::ERR_CLOSED;
    };
    match state.call_li[at].as_ref().expect("the call").state {
      CallState::Pending => return raw::PENDING,
      CallState::Cancelled => {
        state.call_li[at] = None;
        return raw::ERR_CLOSED;
      }
      CallState::Done => {
        let call = state.call_li[at].take().expect("the call");
        call.result
      }
    }
  };
  let mut slot = result_slot(&result);
  // The message of the result is borrowed for this call: the thread keeps the
  // bytes the plugin reads after this entry returns.
  CALL_MESSAGE.with(|message| {
    *message.borrow_mut() = result.message;
    let text = message.borrow();
    slot.message = raw::Str {
      data: text.as_ptr().cast(),
      len: text.len(),
    };
  });
  unsafe { *out = slot };
  raw::OK
}

unsafe extern "C" fn call_cancel(_env: *mut Env, token: raw::CallToken) {
  let mut state = lock_state();
  let Some(at) = state
    .call_li
    .iter()
    .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
  else {
    return;
  };
  let call = state.call_li[at].as_mut().expect("the call");
  if !matches!(call.state, CallState::Pending) {
    return;
  }
  call.state = CallState::Cancelled;
  call.waker = None;
  let ui = call.ui;
  // A task that never ran frees its block on this thread, as the host does.
  if let Some(task) = state.ui_li.get_mut(ui) {
    task.cancelled = true;
    if let Some(drop_fn) = task.drop.take() {
      unsafe { drop_fn(task.data as *mut c_void) };
    }
    task.data = 0;
  }
}

/// Completes the call `token` with `status`, as the UI thread of the host does:
/// the waker of the plugin fires, and a zero waker frees the slot at once.
fn complete_call(token: u64, status: raw::Status) {
  // The result the operation answered at start names the window and its
  // bounds: the completion only says how it went.
  let mut result = {
    let state = lock_state();
    state
      .call_li
      .iter()
      .flatten()
      .find(|call| call.id == token)
      .map_or_else(empty_result, |call| call.result.clone())
  };
  result.status = status;
  complete_call_result(token, result);
}

/// Completes the call `token` with `result`, as the UI thread of the host does.
fn complete_call_result(token: u64, result: FakeResult) {
  let waker = {
    let mut state = lock_state();
    let Some(at) = state
      .call_li
      .iter()
      .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
    else {
      panic!("the call of the test");
    };
    let call = state.call_li[at].as_mut().expect("the call");
    assert!(
      matches!(call.state, CallState::Pending),
      "the call is pending"
    );
    call.result = result;
    call.state = CallState::Done;
    call.waker.take()
  };
  match waker {
    Some(waker) if waker.ctx != 0 => {
      if let Some(wake) = waker.wake {
        // SAFETY: the waker is the one of the plugin, and the id names it.
        unsafe { wake(waker.ctx) };
      }
    }
    // A fire-and-forget call has no future to wake: the host frees the slot.
    _ => {
      let mut state = lock_state();
      let at = state
        .call_li
        .iter()
        .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == token))
        .expect("the call of the test");
      state.call_li[at] = None;
    }
  }
}

/// Runs the tasks the plugin posted for the UI thread, each once: the run, the
/// drop, then the completion of its call.
fn run_ui_tasks() {
  let task_li = take(&mut lock_state().ui_li);
  for task in task_li {
    if task.cancelled {
      continue;
    }
    let status = match task.run {
      Some(run) => unsafe { run(task.data as *mut c_void) },
      None => raw::ERR_ARG,
    };
    if let Some(drop_fn) = task.drop {
      unsafe { drop_fn(task.data as *mut c_void) };
    }
    complete_call(task.token, status);
  }
}

/// Drops the data of a subscription once, and stops its events.
fn drop_subscription(id: u64) {
  let mut state = lock_state();
  let Some(at) = state
    .sub_li
    .iter()
    .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == id))
  else {
    return;
  };
  let sub = state.sub_li[at].as_mut().expect("the subscription");
  if !sub.active {
    return;
  }
  sub.active = false;
  sub.dropped += 1;
  let (drop_fn, data) = (sub.drop, sub.data);
  drop(state);
  if let Some(drop_fn) = drop_fn {
    unsafe { drop_fn(data as *mut c_void) };
  }
}

/// Delivers one event of `kind` to the subscription `id`, as the UI thread of
/// the host does on the thread of the context.
fn deliver_event_kind(id: u64, kind: raw::EventKind) {
  let (cb, data, active) = {
    let state = lock_state();
    let Some(sub) = state.sub_li.iter().flatten().find(|sub| sub.id == id) else {
      return;
    };
    (sub.cb, sub.data, sub.active)
  };
  if !active {
    return;
  }
  if let Some(cb) = cb {
    let event = raw::Event {
      kind,
      window_id: 1,
      generation: 1,
      state: raw::WindowState::default(),
    };
    unsafe { cb(env(), data as *mut c_void, &event) };
  }
}

/// Delivers one shown event to the subscription `id`.
fn deliver_event(id: u64) {
  deliver_event_kind(id, raw::EVENT_SHOWN);
}

/// The tokens of the calls the UI thread has not completed yet.
fn pending_tokens() -> Vec<u64> {
  lock_state()
    .call_li
    .iter()
    .flatten()
    .filter(|call| matches!(call.state, CallState::Pending))
    .map(|call| call.id)
    .collect()
}

/// The one token of a call the UI thread has not completed yet.
fn pending_token() -> u64 {
  let token_li = pending_tokens();
  assert_eq!(token_li.len(), 1, "one call is pending");
  token_li[0]
}

/// The operations the host took since the last reset.
fn take_ops() -> Vec<String> {
  take(&mut lock_state().op_li)
}

/// The state of the window group of the tests, from a clean start.
fn reset_window() {
  let mut state = lock_state();
  state.call_li.clear();
  state.ui_li.clear();
  state.sub_li.clear();
  state.op_li.clear();
  state.next_call_id = 0;
  state.next_sub_id = 0;
  state.next_error = None;
  state.title.clear();
  state.set_bounds = (0, 0, 0, 0);
  state.set_shape = (0, 0);
  state.create_mode = 0;
  state.create_show = 0;
  state.create_center = 0;
  state.create_parent = 0;
}

/// The slot of a wrapper object, as an argument of `TAG_RES`.
fn res_slot(word: raw::Value) -> Slot {
  Slot {
    tag: raw::TAG_RES,
    u: SlotU { val: word },
  }
}

/// The value of a resource goes, as V8 does once the wrapper of it is gone: the
/// host calls the drop of the type, once.
fn finalize_res(at: usize) {
  let (ptr, drop) = {
    let mut locked = lock_state();
    let held = &mut locked.res_li[at];
    if held.taken {
      return;
    }
    held.taken = true;
    held.dropped += 1;
    let bytes = held.bytes;
    let taken = (held.ptr, held.drop);
    locked.accounted -= bytes;
    taken
  };
  if let Some(drop) = drop {
    unsafe { drop(ptr as *mut c_void) };
  }
}

/// The JS function of a closure goes, as V8 does once no reference to it is
/// left: the host drops what the closure holds, once.
fn finalize_closure(at: usize) {
  let (data, drop) = {
    let mut locked = lock_state();
    let Some(Some(closure)) = locked.closure_li.get_mut(at) else {
      return;
    };
    closure.dropped += 1;
    (closure.data, closure.drop)
  };
  if let Some(drop) = drop {
    unsafe { drop(data as *mut c_void) };
  }
}

fn none_slot() -> Slot {
  Slot {
    tag: raw::TAG_NONE,
    u: SlotU { u64: 0 },
  }
}

fn u32_slot(value: u32) -> Slot {
  Slot {
    tag: raw::TAG_U32,
    u: SlotU { u32: value },
  }
}

fn i32_slot(value: i32) -> Slot {
  Slot {
    tag: raw::TAG_I32,
    u: SlotU { i32: value },
  }
}

fn i64_slot(value: i64) -> Slot {
  Slot {
    tag: raw::TAG_I64,
    u: SlotU { i64: value },
  }
}

fn u64_slot(value: u64) -> Slot {
  Slot {
    tag: raw::TAG_U64,
    u: SlotU { u64: value },
  }
}

fn bool_slot(value: bool) -> Slot {
  Slot {
    tag: raw::TAG_BOOL,
    u: SlotU {
      b: i32::from(value),
    },
  }
}

fn f64_slot(value: f64) -> Slot {
  Slot {
    tag: raw::TAG_F64,
    u: SlotU { f64: value },
  }
}

fn str_slot(text: &str) -> Slot {
  Slot {
    tag: raw::TAG_STR,
    u: SlotU {
      str: Str {
        data: text.as_ptr().cast(),
        len: text.len(),
      },
    },
  }
}

fn value_slot(word: raw::Value) -> Slot {
  Slot {
    tag: raw::TAG_VALUE,
    u: SlotU { val: word },
  }
}

/// What the fake host makes of a value for a slot of `tag`.
fn to_slot(value: &Value, tag: Tag, out: &mut Slot) {
  match (value, tag) {
    (Value::Bool(value), raw::TAG_BOOL) => {
      out.tag = raw::TAG_BOOL;
      out.u.b = i32::from(*value);
    }
    (Value::I32(value), raw::TAG_I32) => {
      out.tag = raw::TAG_I32;
      out.u.i32 = *value;
    }
    (Value::U32(value), raw::TAG_U32) => {
      out.tag = raw::TAG_U32;
      out.u.u32 = *value;
    }
    (Value::F64(value), raw::TAG_F64) => {
      out.tag = raw::TAG_F64;
      out.u.f64 = *value;
    }
    (Value::I64(value), raw::TAG_I64) => {
      out.tag = raw::TAG_I64;
      out.u.i64 = *value;
    }
    (Value::U64(value), raw::TAG_U64) => {
      out.tag = raw::TAG_U64;
      out.u.u64 = *value;
    }
    (Value::Str(value), raw::TAG_STR) => {
      // The bytes of the slot outlive the value the table holds.
      let text: Box<str> = value.as_str().into();
      let (data, len) = (text.as_ptr().cast::<c_char>(), text.len());
      lock_state().retain_li.push(text);
      out.tag = raw::TAG_STR;
      out.u.str = Str { data, len };
    }
    (Value::Buf(at), raw::TAG_BUF | raw::TAG_BUF_MUT) => {
      let state = lock_state();
      let Some(buf) = state.buf_li.get(*at) else {
        out.tag = raw::TAG_NONE;
        return;
      };
      // A buffer to write must be one no one else may change under the borrow:
      // no other thread, no resize, and no pin that outlives the call.
      if tag == raw::TAG_BUF_MUT
        && (buf.shared || buf.detached || buf.immutable || buf.resizable || buf.pins != 0)
      {
        out.tag = raw::TAG_NONE;
        return;
      }
      let (data, len) = buf_bytes(buf);
      drop(state);
      out.tag = tag;
      out.u.buf = raw::Buf { data, len };
    }
    _ => out.tag = raw::TAG_NONE,
  }
}

/// What the fake host keeps of a slot.
fn from_slot(slot: &Slot) -> Value {
  match slot.tag {
    raw::TAG_BOOL => Value::Bool(unsafe { slot.u.b != 0 }),
    raw::TAG_I32 => Value::I32(unsafe { slot.u.i32 }),
    raw::TAG_U32 => Value::U32(unsafe { slot.u.u32 }),
    raw::TAG_I64 => Value::I64(unsafe { slot.u.i64 }),
    raw::TAG_U64 => Value::U64(unsafe { slot.u.u64 }),
    raw::TAG_F64 => Value::F64(unsafe { slot.u.f64 }),
    raw::TAG_STR => {
      let (data, len) = unsafe { (slot.u.str.data, slot.u.str.len) };
      if data.is_null() {
        return Value::Str(String::new());
      }
      let bytes = unsafe { slice::from_raw_parts(data.cast::<u8>(), len) };
      Value::Str(String::from_utf8_lossy(bytes).into_owned())
    }
    raw::TAG_VALUE => value_of(unsafe { slot.u.val }).unwrap_or(Value::None),
    _ => Value::None,
  }
}

/// The isolate of a fast call of the tests: `fast_env_of` answers the env of
/// the call for it alone, and none for any other, as a host with no context
/// on the isolate does.
fn fast_isolate() -> *mut c_void {
  (usize::MAX - 7) as *mut c_void
}

/// The env of the context of a fast call (0307), as the host of the tests
/// answers it.
unsafe extern "C" fn fast_env_of(isolate: *mut c_void) -> *mut Env {
  if isolate == fast_isolate() {
    env()
  } else {
    ptr::null_mut()
  }
}

/// The table of the host of the tests, installed once for the process.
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
      window_title_get: Some(window_title_get),
      window_title_set: Some(window_title_set),
      window_focus: Some(window_focus),
      window_minimize: Some(window_minimize),
      window_maximize: Some(window_maximize),
      window_restore: Some(window_restore),
      window_set: Some(window_set),
      value_call: Some(value_call),
      channel_new: Some(channel_new),
      channel_call: Some(channel_call),
      channel_emit: Some(channel_emit),
      channel_drop: Some(channel_drop),
      add_method: Some(add_method),
      fast_env_of: Some(fast_env_of),
    };
    let live = Box::into_raw(Box::new(FakeLive {
      refs: AtomicUsize::new(1),
      alive: AtomicBool::new(true),
    }));
    lock_state().live = Some(live as usize);
    let host: &'static Host = Box::leak(Box::new(host));
    // SAFETY: the table lives for the process.
    unsafe { entry::set_host(host) };
    host
  })
}

/// Registers the plugin with the host of the tests, once: the resources need
/// their types in the table of the host.
fn register() {
  static REGISTERED: OnceLock<()> = OnceLock::new();
  REGISTERED.get_or_init(|| {
    let host = install();
    let mut plugin = raw::Plugin {
      abi_version: raw::ABI_VERSION,
      struct_size: size_of::<raw::Plugin>() as u32,
      plugin_name: ptr::null(),
      register_fn: None,
      context_created: None,
      context_destroyed: None,
    };
    // SAFETY: the host table is the one of the tests, and the table is local.
    assert_eq!(unsafe { web0_plugin_main(host, &mut plugin) }, raw::OK);
    let register_fn = plugin.register_fn.expect("the registration");
    // SAFETY: the registration only hands the descriptors over.
    assert_eq!(unsafe { register_fn(host) }, raw::OK);
  });
}

/// The slot of the resource of a wrapper object.
fn res_at(word: raw::Value) -> usize {
  let Some(Value::Res(at)) = value_of(word) else {
    panic!("the value is a wrapper of a resource");
  };
  at
}

/// A buffer of the host, and the index of its entry in the table.
fn buffer_of(bytes: &[u8]) -> usize {
  let mut state = lock_state();
  state.buf_li.push(HostBuf {
    bytes: bytes.to_vec(),
    shared: false,
    detached: false,
    immutable: false,
    resizable: false,
    pins: 0,
  });
  state.buf_li.len() - 1
}

/// The buffer `at` as a value of the call.
fn buf_word(at: usize) -> raw::Value {
  push(Value::Buf(at))
}

/// The slot of a buffer `at` for an argument of `tag`.
fn buf_slot(at: usize, tag: Tag) -> Slot {
  let mut slot = none_slot();
  to_slot(&Value::Buf(at), tag, &mut slot);
  slot
}

/// The bytes of the buffer `at`.
fn buf_text(at: usize) -> Vec<u8> {
  lock_state().buf_li[at].bytes.clone()
}

/// The pins the context holds.
fn pinned_count() -> usize {
  lock_state().pin_li.iter().flatten().count()
}

/// The close of a context: the flag of its life goes down, and the allocations
/// that were not committed and the pins go, as the host frees them when a
/// context goes away. The life block stays for the values that still hold a
/// reference to it.
fn close_context() {
  let mut state = lock_state();
  if let Some(live) = state.live {
    // SAFETY: the block is the one `install` made, and the references of the
    // values of the plugin keep it alive.
    let block = unsafe { &*(live as *const FakeLive) };
    block.alive.store(false, Ordering::SeqCst);
  }
  for entry in &mut state.pending_li {
    entry.used = false;
    entry.bytes = Vec::new();
  }
  for entry in &mut state.buf_li {
    entry.pins = 0;
  }
  state.pin_li.clear();
}

/// The life of a fresh context, for the tests that follow one that closed: the
/// values of the closed one keep their dead block.
fn reopen_context() {
  let live = Box::into_raw(Box::new(FakeLive {
    refs: AtomicUsize::new(1),
    alive: AtomicBool::new(true),
  }));
  lock_state().live = Some(live as usize);
}

/// A meter JS owns.
fn meter_for(size: u32) -> raw::Value {
  register();
  let (status, ret) = call(&api::__WEB0_FN_MAKE_METER, &[u32_slot(size)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_VALUE);
  unsafe { ret.u.val }
}

/// A slab JS owns.
fn slab_for(len: u32) -> raw::Value {
  register();
  let (status, ret) = call(&api::__WEB0_FN_MAKE_SLAB, &[u32_slot(len)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_VALUE);
  unsafe { ret.u.val }
}

/// The env of a call of the tests. The host calls ignore it.
fn env() -> *mut Env {
  ptr::NonNull::<Env>::dangling().as_ptr()
}

/// Runs the entry of `desc` with `arg_li` and answers its status and slot. The
/// host gives the borrows of the call back when it ends, as the env of a real
/// host does.
fn call(desc: &raw::FnDesc, arg_li: &[Slot]) -> (raw::Status, Slot) {
  call_at(desc, arg_li, env())
}

/// Runs the entry of `desc` in the context `raw`: a second value of the env of
/// the tests is the context of another call, and only compares.
fn call_at(desc: &raw::FnDesc, arg_li: &[Slot], raw: *mut Env) -> (raw::Status, Slot) {
  install();
  register();
  let mark = {
    let mut state = lock_state();
    state.thrown = None;
    state.borrow_li.len()
  };
  let mut ret = none_slot();
  let entry = desc.entry.expect("the slow entry");
  // SAFETY: the slots live for the call, and the entry only reads them.
  let status = unsafe {
    entry(
      raw,
      arg_li.as_ptr(),
      u32::try_from(arg_li.len()).expect("a short list"),
      &mut ret,
    )
  };
  let mut state = lock_state();
  while state.borrow_li.len() > mark {
    let (at, exclusive) = state.borrow_li.pop().expect("a borrow");
    let held = &mut state.res_li[at];
    if exclusive {
      held.exclusive = false;
    } else {
      held.shared -= 1;
    }
  }
  drop(state);
  (status, ret)
}

/// The record of one promise of an async entry: where the future waits, and the
/// id its waker names.
#[derive(Clone, Copy)]
struct PromiseAt {
  at: usize,
  id: u64,
}

/// Runs an async entry as the host does: it makes the promise, records the
/// future, and polls it at once (0306).
fn call_future(desc: &raw::FnDesc, arg_li: &[Slot]) -> PromiseAt {
  let (status, ret) = call(desc, arg_li);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_FUTURE, "the entry answers a future");
  let head = unsafe { ret.u.fut };
  assert!(!head.is_null(), "the entry names a future");
  // SAFETY: the head lives until the host drops the future.
  let future = unsafe { *head };
  let (at, id) = {
    let mut state = lock_state();
    state.next_future_id += 1;
    let id = state.next_future_id;
    let at = state.future_li.len();
    state.future_li.push(Some(FakeFuture {
      id,
      poll: future.poll,
      drop: future.drop,
      data: future.data as usize,
      promise: Promise::Pending,
      finished: false,
    }));
    (at, id)
  };
  poll_future_at(at);
  PromiseAt { at, id }
}

/// One poll of the future `at`, then the settle of its promise where the poll
/// is done: the drop of the head runs once, with the slot of the record.
fn poll_future_at(at: usize) {
  let (id, poll, data) = {
    let state = lock_state();
    let Some(Some(entry)) = state
      .future_li
      .get(at)
      .filter(|entry| entry.as_ref().is_some_and(|entry| !entry.finished))
    else {
      return;
    };
    (entry.id, entry.poll, entry.data)
  };
  let poll = poll.expect("the poll of the future");
  let mut ret = none_slot();
  // SAFETY: the head and the data live until the drop below.
  let status = unsafe {
    poll(
      env(),
      data as *mut c_void,
      raw::Waker {
        ctx: id,
        wake: Some(wake_waker),
      },
      &mut ret,
    )
  };
  {
    let mut state = lock_state();
    state.future_polls += 1;
    let thrown = state.thrown.clone();
    let Some(Some(entry)) = state.future_li.get_mut(at) else {
      return;
    };
    if entry.finished {
      return;
    }
    match status {
      raw::OK => entry.promise = Promise::Resolved(Settled::of(&ret)),
      raw::THROW => {
        entry.promise = Promise::Rejected(thrown.expect("the future throws"));
      }
      raw::PENDING => match thrown {
        // A poll that left an exception on the env rejects the promise, as the
        // host of a real context does (0306).
        Some(thrown) => entry.promise = Promise::Rejected(thrown),
        None => return,
      },
      other => panic!("the poll answers {other}"),
    }
  }
  finish_future(at);
}

/// Lets the future `at` go, as the host does once it settled or its context
/// closed: the drop of the head runs exactly once.
fn finish_future(at: usize) {
  let (drop, data) = {
    let mut state = lock_state();
    let Some(Some(entry)) = state.future_li.get_mut(at) else {
      return;
    };
    if entry.finished {
      return;
    }
    entry.finished = true;
    let drop = entry.drop;
    let data = entry.data;
    state.future_drops += 1;
    (drop, data)
  };
  if let Some(drop) = drop {
    // SAFETY: the head frees the block of the plugin once.
    unsafe { drop(data as *mut c_void) };
  }
}

/// The promise of the future `at`.
fn promise_at(at: usize) -> Promise {
  let state = lock_state();
  state.future_li[at]
    .as_ref()
    .expect("the future of the test")
    .promise
    .clone()
}

/// The waker ids the plugin woke, taken out of the list.
fn take_wakes() -> Vec<u64> {
  take(&mut lock_state().wake_li)
}

/// Polls every future whose waker fired, as the host does on the sequence of
/// the context. A waker of a future that went names nothing.
fn poll_wakes() {
  poll_wakes_of(take_wakes());
}

/// Polls the futures the wakers `wake_li` name: the list a test took out of
/// the host, so that it checks the ids and polls them afterwards.
fn poll_wakes_of(wake_li: Vec<u64>) {
  for id in wake_li {
    let at = {
      let state = lock_state();
      state.future_li.iter().position(|entry| {
        entry
          .as_ref()
          .is_some_and(|entry| !entry.finished && entry.id == id)
      })
    };
    if let Some(at) = at {
      poll_future_at(at);
    }
  }
}

/// Joins the threads of the work of the pool the host started.
fn join_threads() {
  let handle_li = take(&mut lock_state().thread_li);
  for handle in handle_li {
    handle.join().expect("the work of the pool");
  }
}

/// The close of a context: the futures it still polls are dropped, each once.
fn close_futures() {
  let at_li: Vec<usize> = {
    let state = lock_state();
    state
      .future_li
      .iter()
      .enumerate()
      .filter(|(_, entry)| entry.as_ref().is_some_and(|entry| !entry.finished))
      .map(|(at, _)| at)
      .collect()
  };
  for at in at_li {
    finish_future(at);
  }
}

fn text_of(slot: &Slot) -> &str {
  let (data, len) = unsafe { (slot.u.str.data, slot.u.str.len) };
  let bytes = unsafe { slice::from_raw_parts(data.cast::<u8>(), len) };
  str::from_utf8(bytes).expect("UTF-8")
}

fn thrown() -> Thrown {
  lock_state().thrown.clone().expect("the entry throws")
}

fn key_of(text: &str) -> u32 {
  unsafe { key_intern(env(), text.as_ptr().cast(), text.len()) }
}

#[test]
fn a_descriptor_carries_the_signature() {
  let _serial = serial();
  let desc = &api::__WEB0_FN_ADD;
  assert_eq!(desc.abi_version, raw::ABI_VERSION);
  assert_eq!(desc.argc, 2);
  assert_eq!(unsafe { *desc.arg_tag_li }, raw::TAG_U32);
  assert_eq!(desc.ret_tag, raw::TAG_U32);
  let name = unsafe { CStr::from_ptr(desc.name) };
  assert_eq!(name.to_str().expect("UTF-8"), "add");
  let names = unsafe { slice::from_raw_parts(desc.arg_name_li, 2) };
  assert_eq!(
    names
      .iter()
      .map(|ptr| unsafe { CStr::from_ptr(*ptr) }.to_str().expect("UTF-8"))
      .collect::<Vec<_>>(),
    ["a", "b"]
  );
}

#[test]
fn the_plugin_fills_its_table_and_registers_its_functions() {
  let _serial = serial();
  install();
  let mut plugin = raw::Plugin {
    abi_version: raw::ABI_VERSION,
    struct_size: size_of::<raw::Plugin>() as u32,
    plugin_name: ptr::null(),
    register_fn: None,
    context_created: None,
    context_destroyed: None,
  };
  // SAFETY: the host table is the one of the tests, and the table is local.
  let status = unsafe { web0_plugin_main(install() as *const Host, &mut plugin) };
  assert_eq!(status, raw::OK);
  assert_eq!(plugin.abi_version, raw::ABI_VERSION);
  let name = unsafe { CStr::from_ptr(plugin.plugin_name) };
  assert_eq!(name.to_str().expect("UTF-8"), "test");
  register();
  let registered = lock_state().registered.clone();
  assert_eq!(
    registered,
    [
      "add",
      "opt",
      "greet",
      "echo",
      "pair",
      "point_len",
      "make_point",
      "take",
      "list",
      "fast_add",
      "sum_list",
      "tuple_sum",
      "take_vec",
      "i32_echo",
      "bool_echo",
      "i64_echo",
      "u64_echo",
      "f64_echo",
      "opt_field_sum",
      "make_opt_field",
      "fail",
      "boom",
      "named_len",
      "make_meter",
      "take_meter",
      "meter_size",
      "sum_two",
      "twice",
      "make_slab",
      "take_slab",
      "meter_with_cb",
      "has_private",
      "keep_and_read",
      "weak_gone",
      "make_lie",
      "make_answer",
      "make_failing",
      "make_void",
      "stashed_probe",
      "call_fn",
      "call_fn_none",
      "keep_and_call",
      "stash_channel",
      "stashed_sum",
      "emit_stashed",
      "drop_stashed_channel",
      "emit_from_thread",
      "make_counter",
      "bump_through",
      "sum_buf",
      "fill_buf",
      "make_buf",
      "copy_buf",
      "empty_buf",
      "drop_buf",
      "pin_sum",
      "pin_forget",
      "copy_then_slot",
      "commit_twice",
      "copy_box",
      "stash_buf",
      "stash_buf_len",
      "stash_pin",
      "stash_pin_len",
      "drop_stash_buf",
      "async_add",
      "async_fail",
      "async_yield",
      "async_pin_sum",
      "async_gated",
      "async_counted",
      "who",
      "cap_bits",
      "open_window",
      "open_shaped_window",
      "show_and_bounds",
      "window_title",
      "set_title",
      "window_focus",
      "window_minimize",
      "window_maximize",
      "window_restore",
      "window_set",
      "ui_sum",
      "watch",
      "unwatch",
      "async_panic",
      "async_panic_tojs",
      "fast_h",
      "fast_len",
      "fast_narrow",
      "fast_void",
      "fast_fail",
      "fast_boom",
      "fast_assert",
      "make_bomb",
      "make_bomb_fn",
    ]
  );
  // The life of a context: the plugin takes one, and hears its end.
  assert!(plugin.context_created.is_some());
  assert!(plugin.context_destroyed.is_some());
  // The resource types came through with their names, in the order of the
  // module.
  let types: Vec<String> = lock_state()
    .obj_li
    .iter()
    .map(|entry| entry.name.clone())
    .collect();
  assert_eq!(types, ["Meter", "Slab", "Lie", "Counter", "Bomb"]);
}

#[test]
fn a_table_without_the_registration_is_refused() {
  let _serial = serial();
  let size = raw::field_end::<*const c_char>(offset_of!(raw::Plugin, plugin_name));
  let mut plugin = raw::Plugin {
    abi_version: raw::ABI_VERSION,
    struct_size: u32::try_from(size).expect("a size"),
    plugin_name: ptr::null(),
    register_fn: None,
    context_created: None,
    context_destroyed: None,
  };
  // SAFETY: the host table is the one of the tests, and the table is local.
  let status = unsafe { web0_plugin_main(install() as *const Host, &mut plugin) };
  assert_eq!(status, raw::ERR_ABI);
  // Nothing was written: the plugin cannot register with a table this short.
  assert!(plugin.plugin_name.is_null());
}

#[test]
fn integers_cross_both_ways() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_ADD, &[u32_slot(2), u32_slot(40)]);
  assert_eq!(status, raw::OK);
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 42));
}

#[test]
fn an_option_takes_a_missing_slot_and_answers_one() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_OPT, &[]);
  assert_eq!(status, raw::OK);
  assert_eq!(ret.tag, raw::TAG_NONE);
  let (status, ret) = call(&api::__WEB0_FN_OPT, &[u32_slot(3)]);
  assert_eq!(status, raw::OK);
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 3));
}

#[test]
fn a_string_crosses_and_holds_its_bytes_for_the_call() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_GREET, &[str_slot("web0")]);
  assert_eq!(status, raw::OK);
  assert_eq!(text_of(&ret), "hello, web0");
  let (status, ret) = call(&api::__WEB0_FN_ECHO, &[str_slot("borrowed")]);
  assert_eq!(status, raw::OK);
  assert_eq!(text_of(&ret), "borrowed");
}

#[test]
fn a_tuple_crosses_as_an_array() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_PAIR, &[u32_slot(7)]);
  assert_eq!(status, raw::OK);
  assert_eq!(ret.tag, raw::TAG_VALUE);
  let Some(Value::Arr(items)) = value_of(unsafe { ret.u.val }) else {
    panic!("the tuple is an array");
  };
  assert_eq!(items, [Some(Value::U32(7)), Some(Value::U32(8))].to_vec());
}

#[test]
fn a_struct_crosses_as_an_object() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_MAKE_POINT, &[f64_slot(3.0), f64_slot(4.0)]);
  assert_eq!(status, raw::OK);
  assert_eq!(ret.tag, raw::TAG_VALUE);
  let word = unsafe { ret.u.val };
  let x = key_of("x");
  let y = key_of("y");
  assert_eq!(
    value_of(word),
    Some(Value::Obj(BTreeMap::from([
      (x, Value::F64(3.0)),
      (y, Value::F64(4.0)),
    ])))
  );
  // The same object feeds the other function: 3-4-5.
  let (status, len) = call(&api::__WEB0_FN_POINT_LEN, &[value_slot(word)]);
  assert_eq!(status, raw::OK);
  assert_eq!(unsafe { len.u.f64 }, 5.0);
}

#[test]
fn a_renamed_field_keeps_its_js_name() {
  let _serial = serial();
  let obj = push(Value::Obj(BTreeMap::new()));
  let key = key_of("n");
  unsafe {
    assert_eq!(obj_set(env(), obj, key, &str_slot("four")), raw::OK);
  }
  let (status, ret) = call(&api::__WEB0_FN_NAMED_LEN, &[value_slot(obj)]);
  assert_eq!(status, raw::OK);
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 4));
}

#[test]
fn the_rest_takes_the_arguments_beyond_the_signature() {
  let _serial = serial();
  let extra = push(Value::U32(9));
  let (status, ret) = call(
    &api::__WEB0_FN_TAKE,
    &[u32_slot(1), value_slot(extra), value_slot(extra)],
  );
  assert_eq!(status, raw::OK);
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 3));
}

#[test]
fn a_vec_of_numbers_answers_an_array_of_them() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_LIST, &[u32_slot(3)]);
  assert_eq!(status, raw::OK);
  let Some(Value::Arr(items)) = value_of(unsafe { ret.u.val }) else {
    panic!("the list is an array");
  };
  assert_eq!(items, [0, 1, 2].map(|n| Some(Value::U32(n))).to_vec());
}

#[test]
fn a_missing_argument_names_the_function_and_the_argument() {
  let _serial = serial();
  let (status, _) = call(&api::__WEB0_FN_ADD, &[u32_slot(1)]);
  assert_eq!(status, raw::THROW);
  let error = thrown();
  assert_eq!(error.kind, raw::ERR_KIND_TYPE);
  assert_eq!(error.message, "add: the argument \"b\" is missing");
}

#[test]
fn a_value_of_another_type_names_both_types() {
  let _serial = serial();
  let (status, _) = call(&api::__WEB0_FN_ADD, &[str_slot("no"), u32_slot(1)]);
  assert_eq!(status, raw::THROW);
  let thrown = thrown();
  assert_eq!(thrown.kind, raw::ERR_KIND_TYPE);
  assert_eq!(
    thrown.message,
    "add: the argument \"a\" wants number, got string"
  );
}

#[test]
fn an_error_of_the_plugin_crosses_with_its_kind_and_code() {
  let _serial = serial();
  let (status, _) = call(&api::__WEB0_FN_FAIL, &[]);
  assert_eq!(status, raw::THROW);
  let thrown = thrown();
  assert_eq!(thrown.kind, raw::ERR_KIND_RANGE);
  assert_eq!(thrown.message, "out of the line");
  assert_eq!(thrown.code, Some(7));
  assert!(thrown.class.is_empty());
}

#[test]
fn integers_of_every_width_cross() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_I32_ECHO, &[i32_slot(-5)]);
  assert_eq!(status, raw::OK);
  assert_eq!((ret.tag, unsafe { ret.u.i32 }), (raw::TAG_I32, -5));
  let (status, ret) = call(&api::__WEB0_FN_BOOL_ECHO, &[bool_slot(true)]);
  assert_eq!(status, raw::OK);
  assert_eq!((ret.tag, unsafe { ret.u.b }), (raw::TAG_BOOL, 1));
}

#[test]
fn an_i64_keeps_every_value_across_both_bounds() {
  let _serial = serial();
  for value in [
    -9007199254740993,
    -9007199254740992,
    -1,
    0,
    9007199254740992,
    9007199254740993,
  ] {
    let (status, ret) = call(&api::__WEB0_FN_I64_ECHO, &[i64_slot(value)]);
    assert_eq!(status, raw::OK);
    assert_eq!((ret.tag, unsafe { ret.u.i64 }), (raw::TAG_I64, value));
  }
  for value in [0, 9007199254740992, 9007199254740993, u64::MAX] {
    let (status, ret) = call(&api::__WEB0_FN_U64_ECHO, &[u64_slot(value)]);
    assert_eq!(status, raw::OK);
    assert_eq!((ret.tag, unsafe { ret.u.u64 }), (raw::TAG_U64, value));
  }
}

#[test]
fn a_float_keeps_nan_and_infinity() {
  let _serial = serial();
  for value in [f64::NAN, f64::INFINITY, f64::NEG_INFINITY, -0.0] {
    let (status, ret) = call(&api::__WEB0_FN_F64_ECHO, &[f64_slot(value)]);
    assert_eq!(status, raw::OK);
    assert_eq!(ret.tag, raw::TAG_F64);
    let got = unsafe { ret.u.f64 };
    assert!(got.to_bits() == value.to_bits(), "{value} crossed as {got}");
  }
}

#[test]
fn an_empty_string_crosses() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_ECHO, &[str_slot("")]);
  assert_eq!(status, raw::OK);
  assert_eq!(text_of(&ret), "");
  let (status, ret) = call(&api::__WEB0_FN_GREET, &[str_slot("")]);
  assert_eq!(status, raw::OK);
  assert_eq!(text_of(&ret), "hello, ");
}

#[test]
fn an_array_feeds_a_vec() {
  let _serial = serial();
  let arr = unsafe { arr_new(env(), 3) };
  for (at, value) in [1, 2, 3].into_iter().enumerate() {
    unsafe {
      assert_eq!(
        arr_set(
          env(),
          arr,
          u32::try_from(at).expect("an index"),
          &u32_slot(value)
        ),
        raw::OK
      );
    }
  }
  let (status, ret) = call(&api::__WEB0_FN_SUM_LIST, &[value_slot(arr)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 6));
}

#[test]
fn a_tuple_argument_is_an_array() {
  let _serial = serial();
  let arr = unsafe { arr_new(env(), 2) };
  unsafe {
    assert_eq!(arr_set(env(), arr, 0, &u32_slot(20)), raw::OK);
    assert_eq!(arr_set(env(), arr, 1, &u32_slot(22)), raw::OK);
  }
  let (status, ret) = call(&api::__WEB0_FN_TUPLE_SUM, &[value_slot(arr)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 42));
}

#[test]
fn a_vec_of_values_takes_the_rest() {
  let _serial = serial();
  let extra = push(Value::U32(9));
  let (status, ret) = call(
    &api::__WEB0_FN_TAKE_VEC,
    &[u32_slot(1), value_slot(extra), value_slot(extra)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 3));
}

#[test]
fn an_option_field_may_be_absent() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_MAKE_OPT_FIELD, &[u32_slot(2)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let word = unsafe { ret.u.val };
  let Some(Value::Obj(map)) = value_of(word) else {
    panic!("the field is an object");
  };
  assert_eq!(map.get(&key_of("a")), Some(&Value::U32(2)));
  // A `None` field crosses as undefined, which the other side reads as None.
  assert_eq!(map.get(&key_of("b")), Some(&Value::None));
  let (status, ret) = call(&api::__WEB0_FN_OPT_FIELD_SUM, &[value_slot(word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 2));
}

#[test]
fn a_hole_names_the_element_it_misses() {
  let _serial = serial();
  let arr = unsafe { arr_new(env(), 3) };
  unsafe {
    assert_eq!(arr_set(env(), arr, 0, &u32_slot(1)), raw::OK);
    assert_eq!(arr_set(env(), arr, 2, &u32_slot(3)), raw::OK);
  }
  let (status, _) = call(&api::__WEB0_FN_SUM_LIST, &[value_slot(arr)]);
  assert_eq!(status, raw::THROW);
  let thrown = thrown();
  assert_eq!(thrown.kind, raw::ERR_KIND_TYPE);
  assert_eq!(
    thrown.message,
    "sum_list: the argument \"value_li\" the element is missing"
  );
}

#[test]
fn a_null_element_is_a_missing_value() {
  let _serial = serial();
  let arr = unsafe { arr_new(env(), 3) };
  unsafe {
    assert_eq!(arr_set(env(), arr, 0, &u32_slot(1)), raw::OK);
    // The host writes an undefined for an empty slot: the element is there and
    // owns nothing the conversion takes.
    assert_eq!(arr_set(env(), arr, 1, &none_slot()), raw::OK);
    assert_eq!(arr_set(env(), arr, 2, &u32_slot(3)), raw::OK);
  }
  let (status, _) = call(&api::__WEB0_FN_SUM_LIST, &[value_slot(arr)]);
  assert_eq!(status, raw::THROW);
  let missing = thrown();
  assert_eq!(missing.kind, raw::ERR_KIND_TYPE);
  assert_eq!(
    missing.message,
    "sum_list: the argument \"value_li\" the element is missing"
  );
}

#[test]
fn an_array_over_the_cap_is_refused_on_both_sides() {
  let _serial = serial();
  const MAX_ELEMENTS: u32 = 1 << 20;
  // A return of more elements than one array crosses with.
  let (status, _) = call(&api::__WEB0_FN_LIST, &[u32_slot(MAX_ELEMENTS + 1)]);
  assert_eq!(status, raw::THROW);
  let too_long = thrown();
  assert_eq!(too_long.kind, raw::ERR_KIND_TYPE);
  assert_eq!(too_long.message, "the array is too long");
  // An argument of more elements.
  let arr = unsafe { arr_new(env(), MAX_ELEMENTS + 1) };
  let (status, _) = call(&api::__WEB0_FN_SUM_LIST, &[value_slot(arr)]);
  assert_eq!(status, raw::THROW);
  let too_long = thrown();
  assert_eq!(too_long.kind, raw::ERR_KIND_TYPE);
  assert_eq!(
    too_long.message,
    "sum_list: the argument \"value_li\" the array is too long"
  );
}

#[test]
fn a_value_of_the_wrong_shape_names_the_types() {
  let _serial = serial();
  let number = push(Value::U32(3));

  let (status, _) = call(&api::__WEB0_FN_POINT_LEN, &[value_slot(number)]);
  assert_eq!(status, raw::THROW);
  let wrong = thrown();
  assert_eq!(wrong.kind, raw::ERR_KIND_TYPE);
  assert_eq!(
    wrong.message,
    "point_len: the argument \"p\" the field \"x\" wants object"
  );

  let (status, _) = call(&api::__WEB0_FN_TUPLE_SUM, &[value_slot(number)]);
  assert_eq!(status, raw::THROW);
  let wrong = thrown();
  assert_eq!(wrong.kind, raw::ERR_KIND_TYPE);
  assert_eq!(
    wrong.message,
    "tuple_sum: the argument \"pair\" the element wants array"
  );

  let (status, _) = call(&api::__WEB0_FN_SUM_LIST, &[value_slot(number)]);
  assert_eq!(status, raw::THROW);
  let wrong = thrown();
  assert_eq!(wrong.kind, raw::ERR_KIND_TYPE);
  assert_eq!(
    wrong.message,
    "sum_list: the argument \"value_li\" the array wants object"
  );
}

#[cfg(panic = "unwind")]
#[test]
fn a_panic_becomes_an_error() {
  let _serial = serial();
  let (status, _) = call(&api::__WEB0_FN_BOOM, &[]);
  assert_eq!(status, raw::THROW);
  let thrown = thrown();
  assert_eq!(thrown.kind, raw::ERR_KIND_ERROR);
  assert_eq!(thrown.message, "the plugin panicked");
}

#[test]
fn a_resource_crosses_as_a_wrapper_and_a_take_drops_the_value() {
  let _serial = serial();
  let dropped = api::METER_DROPPED.load(Ordering::SeqCst);
  let word = meter_for(8);
  let at = res_at(word);
  {
    let state = lock_state();
    let held = &state.res_li[at];
    assert!(!held.taken);
    assert_ne!(held.ptr, 0);
    // A meter holds nothing outside the heap.
    assert_eq!(held.bytes, 0);
  }

  // A `Take<T>` parameter closes the wrapper and hands the value back, which
  // Rust drops at the end of its scope.
  let (status, ret) = call(&api::__WEB0_FN_TAKE_METER, &[res_slot(word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 8));
  assert_eq!(api::METER_DROPPED.load(Ordering::SeqCst), dropped + 1);
  assert!(lock_state().res_li[at].taken);

  // The same wrapper again is closed, not a second value.
  let (status, _) = call(&api::__WEB0_FN_TAKE_METER, &[res_slot(word)]);
  assert_eq!(status, raw::THROW);
  let closed = thrown();
  assert_eq!(closed.kind, raw::ERR_KIND_TYPE);
  assert_eq!(
    closed.message,
    "take_meter: the argument \"meter\" the resource is closed"
  );
}

#[test]
fn a_shared_borrow_reads_the_value_and_an_exclusive_one_is_refused() {
  let _serial = serial();
  let word = meter_for(8);

  let (status, ret) = call(&api::__WEB0_FN_METER_SIZE, &[res_slot(word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 8));

  // Two shared borrows of the same value are fine, and the borrows go back with
  // the call.
  let (status, ret) = call(&api::__WEB0_FN_SUM_TWO, &[res_slot(word), res_slot(word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 16));
  let at = res_at(word);
  {
    let state = lock_state();
    let held = &state.res_li[at];
    assert_eq!(held.shared, 0);
    assert!(!held.exclusive);
  }

  // The shared borrow of the first argument and the exclusive one of the second
  // would alias the same value: the host refuses.
  let (status, _) = call(&api::__WEB0_FN_TWICE, &[res_slot(word), res_slot(word)]);
  assert_eq!(status, raw::THROW);
  let borrowed = thrown();
  assert_eq!(borrowed.kind, raw::ERR_KIND_TYPE);
  assert_eq!(
    borrowed.message,
    "twice: the argument \"second\" the resource is borrowed"
  );

  // A wrapper of another type names the type the call wants.
  let slab = slab_for(4);
  let (status, _) = call(&api::__WEB0_FN_METER_SIZE, &[res_slot(slab)]);
  assert_eq!(status, raw::THROW);
  let other = thrown();
  assert_eq!(
    other.message,
    "meter_size: the argument \"meter\" wants Meter, got another resource"
  );
}

#[test]
fn the_bytes_of_a_resource_are_in_the_accounting_until_it_goes() {
  let _serial = serial();
  let accounted = lock_state().accounted;
  let word = slab_for(1024);
  let at = res_at(word);
  assert_eq!(lock_state().accounted, accounted + 1024);

  // V8 collects the wrapper: the host drops the value and gives the bytes back.
  finalize_res(at);
  assert_eq!(lock_state().accounted, accounted);

  // A take gives them back as well, without a drop of the host.
  let word = slab_for(64);
  let (status, ret) = call(&api::__WEB0_FN_TAKE_SLAB, &[res_slot(word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 64));
  assert_eq!(lock_state().accounted, accounted);
}

#[test]
fn a_private_slot_carries_a_callback_js_cannot_see() {
  let _serial = serial();
  let callback = push(Value::U32(7));
  let (status, ret) = call(
    &api::__WEB0_FN_METER_WITH_CB,
    &[u32_slot(5), value_slot(callback)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let wrapper = unsafe { ret.u.val };

  let (status, ret) = call(
    &api::__WEB0_FN_HAS_PRIVATE,
    &[value_slot(wrapper), str_slot("on")],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(unsafe { ret.u.b }, 1);

  let (status, ret) = call(
    &api::__WEB0_FN_HAS_PRIVATE,
    &[value_slot(wrapper), str_slot("off")],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(unsafe { ret.u.b }, 0);
}

#[test]
fn a_kept_value_is_read_by_its_handle_and_let_go() {
  let _serial = serial();
  let value = push(Value::Str("kept".into()));
  let (status, ret) = call(&api::__WEB0_FN_KEEP_AND_READ, &[value_slot(value)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(unsafe { ret.u.b }, 1);

  // The handle went back with the drop of the `Js` value.
  let state = lock_state();
  assert!(state.handle_li.iter().all(|entry| !entry.used));
}

#[test]
fn an_observed_value_is_gone_once_v8_collected_it() {
  let _serial = serial();
  let value = push(Value::U32(3));
  let (status, ret) = call(&api::__WEB0_FN_WEAK_GONE, &[value_slot(value)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(unsafe { ret.u.b }, 0);

  // The value goes while the plugin holds the handle: a weak handle does not
  // keep it.
  lock_state().collected = true;
  let (status, ret) = call(&api::__WEB0_FN_WEAK_GONE, &[value_slot(value)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(unsafe { ret.u.b }, 1);
  lock_state().collected = false;

  let state = lock_state();
  assert!(state.handle_li.iter().all(|entry| !entry.used));
}

#[test]
fn a_closure_becomes_a_function_the_host_calls() {
  let _serial = serial();
  let dropped = api::CLOSURE_DROPPED.load(Ordering::SeqCst);
  let (status, ret) = call(&api::__WEB0_FN_MAKE_ANSWER, &[u32_slot(42)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_VALUE);
  let Some(Value::Fn(at)) = value_of(unsafe { ret.u.val }) else {
    panic!("the answer is a function");
  };
  let (data, call) = {
    let state = lock_state();
    let closure = state.closure_li[at].as_ref().expect("the closure");
    (closure.data, closure.call)
  };

  // The host calls the closure as the function: the arguments cross as values.
  let mut answer = none_slot();
  let status = unsafe { call(env(), data as *mut c_void, ptr::null(), 0, &mut answer) };
  assert_eq!(status, raw::OK);
  assert_eq!((answer.tag, unsafe { answer.u.u32 }), (raw::TAG_U32, 42));

  // The closure goes with the function: the host drops what it holds, once.
  finalize_closure(at);
  assert_eq!(api::CLOSURE_DROPPED.load(Ordering::SeqCst), dropped + 1);
}

#[test]
fn a_handle_of_an_older_generation_is_closed() {
  let _serial = serial();
  let value = push(Value::U32(1));
  let first = unsafe { keep(env(), &value_slot(value)) };
  unsafe { drop_keep(env(), first) };
  // The slot comes back with another generation, so the old handle names no
  // value.
  let second = unsafe { keep(env(), &value_slot(value)) };
  assert_ne!(first, second);
  let mut slot = none_slot();
  assert_eq!(unsafe { kept(env(), first, &mut slot) }, raw::ERR_CLOSED);
  assert_eq!(unsafe { kept(env(), second, &mut slot) }, raw::OK);
  assert_eq!(value_of(unsafe { slot.u.val }), Some(Value::U32(1)));
  unsafe { drop_keep(env(), second) };

  // A weak handle is no strong one.
  let weak = unsafe { weak_ref(env(), &value_slot(value)) };
  assert_eq!(unsafe { kept(env(), weak, &mut slot) }, raw::ERR_CLOSED);
  unsafe { drop_weak(env(), weak) };
}

#[test]
fn a_reference_parameter_crosses_as_a_resource_and_the_env_is_no_argument() {
  let _serial = serial();
  let desc = &api::__WEB0_FN_METER_SIZE;
  assert_eq!(desc.argc, 1);
  assert_eq!(unsafe { *desc.arg_tag_li }, raw::TAG_RES);
  assert_eq!(desc.ret_tag, raw::TAG_U32);

  // The env of the call and the two arguments of the function: the env is none
  // of them.
  let desc = &api::__WEB0_FN_METER_WITH_CB;
  assert_eq!(desc.argc, 2);
  assert_eq!(
    unsafe { slice::from_raw_parts(desc.arg_tag_li, 2) },
    [raw::TAG_U32, raw::TAG_VALUE]
  );
  let names = unsafe { slice::from_raw_parts(desc.arg_name_li, 2) };
  assert_eq!(
    names
      .iter()
      .map(|ptr| unsafe { CStr::from_ptr(*ptr) }.to_str().expect("UTF-8"))
      .collect::<Vec<_>>(),
    ["size", "cb"]
  );
}

#[test]
fn a_value_past_the_bytes_cap_is_refused_and_kept() {
  let _serial = serial();
  let dropped = api::LIE_DROPPED.load(Ordering::SeqCst);
  let resources = lock_state().res_li.len();
  let (status, _) = call(&api::__WEB0_FN_MAKE_LIE, &[]);
  assert_eq!(status, raw::THROW);
  let refused = thrown();
  assert_eq!(refused.kind, raw::ERR_KIND_ERROR);
  assert_eq!(refused.message, "the resource reports too many bytes");
  // The host was never asked for a wrapper, and the value is the one of the plugin
  // again: the `Own` drops it on the way out of the entry.
  assert_eq!(lock_state().res_li.len(), resources);
  assert_eq!(api::LIE_DROPPED.load(Ordering::SeqCst), dropped + 1);
}

#[test]
fn a_buffer_of_js_is_summed_without_an_allocation() {
  let _serial = serial();
  let at = buffer_of(&[1, 2, 3, 4]);
  let slot = buf_slot(at, raw::TAG_BUF);
  // The warm call fills the tables of the host.
  assert_eq!(call(&api::__WEB0_FN_SUM_BUF, &[slot]).0, raw::OK);
  let ((status, ret), allocations) = count_allocations(|| call(&api::__WEB0_FN_SUM_BUF, &[slot]));
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u64 }), (raw::TAG_U64, 10));
  // The bytes cross as a borrow: no copy, and no allocation inside the entry.
  assert_eq!(allocations, 0);
}

#[test]
fn an_empty_buffer_gives_an_empty_slice() {
  let _serial = serial();
  let at = buffer_of(&[]);
  let (status, ret) = call(&api::__WEB0_FN_SUM_BUF, &[buf_slot(at, raw::TAG_BUF)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u64 }), (raw::TAG_U64, 0));
  // The same empty buffer to write: the slice is empty, not a null one.
  let (status, ret) = call(
    &api::__WEB0_FN_FILL_BUF,
    &[buf_slot(at, raw::TAG_BUF_MUT), u32_slot(7)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 0));
}

#[test]
fn a_buffer_to_write_is_written_in_place() {
  let _serial = serial();
  let at = buffer_of(&[0; 4]);
  let (status, ret) = call(
    &api::__WEB0_FN_FILL_BUF,
    &[buf_slot(at, raw::TAG_BUF_MUT), u32_slot(9)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 4));
  // The plugin wrote the bytes of the host, not a copy of them.
  assert_eq!(buf_text(at), [9; 4]);
}

#[test]
fn a_buffer_another_thread_or_js_may_change_is_refused_to_write() {
  let _serial = serial();
  for flag in ["shared", "detached", "immutable", "resizable"] {
    let at = buffer_of(&[1, 2]);
    match flag {
      "shared" => lock_state().buf_li[at].shared = true,
      "detached" => lock_state().buf_li[at].detached = true,
      "immutable" => lock_state().buf_li[at].immutable = true,
      _ => lock_state().buf_li[at].resizable = true,
    }
    // The host fills no slot for a buffer it refuses, and the argument of the
    // plugin is missing.
    let (status, _) = call(
      &api::__WEB0_FN_FILL_BUF,
      &[buf_slot(at, raw::TAG_BUF_MUT), u32_slot(1)],
    );
    assert_eq!(status, raw::THROW, "{flag}");
    let refused = thrown();
    assert_eq!(refused.kind, raw::ERR_KIND_TYPE, "{flag}");
    assert_eq!(
      refused.message, "fill_buf: the argument \"bytes\" is missing",
      "{flag}"
    );
  }
}

#[test]
fn a_value_of_another_type_names_the_buffer_it_wants() {
  let _serial = serial();
  let (status, _) = call(&api::__WEB0_FN_SUM_BUF, &[str_slot("no")]);
  assert_eq!(status, raw::THROW);
  let wrong = thrown();
  assert_eq!(wrong.kind, raw::ERR_KIND_TYPE);
  assert_eq!(
    wrong.message,
    "sum_buf: the argument \"bytes\" wants buffer, got string"
  );
  let (status, _) = call(&api::__WEB0_FN_FILL_BUF, &[str_slot("no"), u32_slot(1)]);
  assert_eq!(status, raw::THROW);
  let wrong = thrown();
  assert_eq!(
    wrong.message,
    "fill_buf: the argument \"bytes\" wants writable buffer, got string"
  );
}

#[test]
fn the_bytes_of_the_host_are_filled_and_committed_once() {
  let _serial = serial();
  let (commits, aborts) = {
    let state = lock_state();
    (state.commit_calls, state.abort_calls)
  };
  let (status, ret) = call(&api::__WEB0_FN_MAKE_BUF, &[u32_slot(4), u32_slot(7)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_VALUE);
  let Some(Value::Buf(at)) = value_of(unsafe { ret.u.val }) else {
    panic!("the buffer is a value of the host");
  };
  assert_eq!(buf_text(at), [7; 4]);
  let state = lock_state();
  assert_eq!(state.commit_calls, commits + 1);
  // The allocation was committed, so nothing aborts it.
  assert_eq!(state.abort_calls, aborts);
  assert!(state.pending_li.iter().all(|entry| !entry.used));
}

#[test]
fn bytes_the_plugin_holds_cross_with_one_copy() {
  let _serial = serial();
  let copies = lock_state().buf_new_calls;
  let (status, ret) = call(&api::__WEB0_FN_COPY_BUF, &[str_slot("hey")]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_VALUE);
  let Some(Value::Buf(at)) = value_of(unsafe { ret.u.val }) else {
    panic!("the buffer is a value of the host");
  };
  assert_eq!(buf_text(at), b"hey");
  // The host copied the bytes once, and made no allocation of its own.
  assert_eq!(lock_state().buf_new_calls, copies + 1);
  assert!(lock_state().pending_li.iter().all(|entry| !entry.used));
}

#[test]
fn an_empty_allocation_commits_as_an_empty_buffer() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_EMPTY_BUF, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_VALUE);
  let Some(Value::Buf(at)) = value_of(unsafe { ret.u.val }) else {
    panic!("the buffer is a value of the host");
  };
  assert!(buf_text(at).is_empty());
}

#[test]
fn an_allocation_that_never_crossed_is_aborted() {
  let _serial = serial();
  let aborts = lock_state().abort_calls;
  let (status, _) = call(&api::__WEB0_FN_DROP_BUF, &[u32_slot(8)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  // The drop of the value never committed aborted the allocation.
  assert_eq!(lock_state().abort_calls, aborts + 1);
  assert!(lock_state().pending_li.iter().all(|entry| !entry.used));
}

#[test]
fn a_commit_the_host_refuses_leaves_the_bytes_with_the_plugin() {
  let _serial = serial();
  let aborts = lock_state().abort_calls;
  lock_state().refuse_commit = true;
  let (status, _) = call(&api::__WEB0_FN_MAKE_BUF, &[u32_slot(4), u32_slot(1)]);
  lock_state().refuse_commit = false;
  assert_eq!(status, raw::THROW);
  let refused = thrown();
  assert_eq!(refused.kind, raw::ERR_KIND_ERROR);
  assert_eq!(refused.message, "the host cannot commit bytes");
  // The value kept the allocation, and its drop aborted it.
  assert_eq!(lock_state().abort_calls, aborts + 1);
  assert!(lock_state().pending_li.iter().all(|entry| !entry.used));
}

#[test]
fn a_pin_keeps_the_bytes_past_the_call() {
  let _serial = serial();
  let at = buffer_of(&[3, 4, 5]);
  let (status, ret) = call(&api::__WEB0_FN_PIN_SUM, &[value_slot(buf_word(at))]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u64 }), (raw::TAG_U64, 12));
  // The pin went back with the value of the call.
  assert_eq!(pinned_count(), 0);
}

#[test]
fn a_pin_outside_a_call_is_released_by_the_close_of_the_context() {
  let _serial = serial();
  let at = buffer_of(&[1, 2]);
  let (status, ret) = call(&api::__WEB0_FN_PIN_FORGET, &[value_slot(buf_word(at))]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 2));
  // The pin was forgotten, so the plugin holds no value to release it.
  assert_eq!(pinned_count(), 1);
  close_context();
  assert_eq!(pinned_count(), 0);
  reopen_context();
}

#[test]
fn a_pin_is_released_once() {
  let _serial = serial();
  let at = buffer_of(&[1]);
  let mut data: *const u8 = ptr::null();
  let mut len = 0usize;
  let mut pin = 0;
  // SAFETY: the buffer is a value of the host, and the outputs are local.
  assert_eq!(
    unsafe { buf_pin(env(), buf_word(at), &mut data, &mut len, &mut pin) },
    raw::OK
  );
  assert!(!data.is_null());
  assert_eq!((len, pinned_count()), (1, 1));
  let unpins = lock_state().unpin_calls;
  unsafe { buf_unpin(env(), pin) };
  let after_first = lock_state().unpin_calls;
  assert_eq!((after_first, pinned_count()), (unpins + 1, 0));
  // A second release of the same pin is a no-op.
  unsafe { buf_unpin(env(), pin) };
  assert_eq!(lock_state().unpin_calls, unpins + 1);
}

#[test]
fn a_value_that_is_no_buffer_is_no_pin() {
  let _serial = serial();
  let number = push(Value::U32(3));
  let (status, _) = call(&api::__WEB0_FN_PIN_SUM, &[value_slot(number)]);
  assert_eq!(status, raw::THROW);
  let wrong = thrown();
  assert_eq!(wrong.kind, raw::ERR_KIND_TYPE);
  assert_eq!(wrong.message, "wants buffer");
}

#[test]
fn the_descriptors_name_the_buffer_tags() {
  let _serial = serial();
  let desc = &api::__WEB0_FN_SUM_BUF;
  assert_eq!(desc.argc, 1);
  assert_eq!(unsafe { *desc.arg_tag_li }, raw::TAG_BUF);
  assert_eq!(desc.ret_tag, raw::TAG_U64);
  let desc = &api::__WEB0_FN_FILL_BUF;
  assert_eq!(unsafe { *desc.arg_tag_li }, raw::TAG_BUF_MUT);
  assert_eq!(desc.ret_tag, raw::TAG_U32);
  // The bytes a plugin gives back are a JS value of the call.
  assert_eq!(api::__WEB0_FN_MAKE_BUF.ret_tag, raw::TAG_VALUE);
  assert_eq!(api::__WEB0_FN_COPY_BUF.ret_tag, raw::TAG_VALUE);
}

#[test]
fn an_allocation_the_host_refuses_leaves_nothing_behind() {
  let _serial = serial();
  let aborts = lock_state().abort_calls;
  lock_state().refuse_alloc = true;
  let (status, _) = call(&api::__WEB0_FN_MAKE_BUF, &[u32_slot(4), u32_slot(1)]);
  lock_state().refuse_alloc = false;
  assert_eq!(status, raw::THROW);
  let refused = thrown();
  assert_eq!(refused.kind, raw::ERR_KIND_ERROR);
  assert_eq!(refused.message, "the host cannot allocate bytes");
  // There is no allocation to abort.
  assert_eq!(lock_state().abort_calls, aborts);
}

#[test]
fn a_commit_of_another_length_is_refused_and_kept() {
  let _serial = serial();
  let mut data: *mut u8 = ptr::null_mut();
  let mut token = 0;
  // SAFETY: the host of the tests, and local outputs.
  assert_eq!(
    unsafe { buf_alloc(env(), 4, &mut data, &mut token) },
    raw::OK
  );
  assert!(!data.is_null());
  let mut slot = none_slot();
  // SAFETY: the host of the tests, and a local slot.
  assert_eq!(
    unsafe { buf_commit(env(), token, 3, &mut slot) },
    raw::ERR_ARG
  );
  // The allocation stayed with the plugin, and the full length commits.
  assert!(lock_state().pending_li.iter().any(|entry| entry.used));
  // SAFETY: the host of the tests, and a local slot.
  assert_eq!(unsafe { buf_commit(env(), token, 4, &mut slot) }, raw::OK);
  assert_eq!(slot.tag, raw::TAG_VALUE);
}

#[test]
fn a_value_crosses_once() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_COMMIT_TWICE, &[str_slot("ab")]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  // The second commit was refused.
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 1));
}

#[test]
fn a_slice_of_the_plugin_survives_the_commit() {
  let _serial = serial();
  let (status, ret) = call(&api::__WEB0_FN_COPY_THEN_SLOT, &[str_slot("abc")]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  // The value kept its bytes, so the slice taken before the commit is the same
  // one after it.
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 3));
}

#[test]
fn the_bytes_of_a_box_cross_with_one_copy() {
  let _serial = serial();
  let copies = lock_state().buf_new_calls;
  let (status, ret) = call(&api::__WEB0_FN_COPY_BOX, &[str_slot("boxed")]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Some(Value::Buf(at)) = value_of(unsafe { ret.u.val }) else {
    panic!("the buffer is a value of the host");
  };
  assert_eq!(buf_text(at), b"boxed");
  assert_eq!(lock_state().buf_new_calls, copies + 1);
}

#[test]
fn a_pin_and_a_writable_borrow_of_one_buffer_cannot_coexist() {
  let _serial = serial();
  let at = buffer_of(&[1, 2]);
  let mut data: *const u8 = ptr::null();
  let mut len = 0usize;
  let mut pin = 0;
  // SAFETY: the host of the tests, and local outputs.
  assert_eq!(
    unsafe { buf_pin(env(), buf_word(at), &mut data, &mut len, &mut pin) },
    raw::OK
  );
  assert_eq!(lock_state().buf_li[at].pins, 1);
  // A shared read of a pinned buffer is fine.
  let (status, ret) = call(&api::__WEB0_FN_SUM_BUF, &[buf_slot(at, raw::TAG_BUF)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u64 }), (raw::TAG_U64, 3));
  // An exclusive borrow of it is not: the pin hands out the same bytes.
  let (status, _) = call(
    &api::__WEB0_FN_FILL_BUF,
    &[buf_slot(at, raw::TAG_BUF_MUT), u32_slot(9)],
  );
  assert_eq!(status, raw::THROW);
  let borrowed = thrown();
  assert_eq!(
    borrowed.message,
    "fill_buf: the argument \"bytes\" is missing"
  );
  unsafe { buf_unpin(env(), pin) };
  assert_eq!(lock_state().buf_li[at].pins, 0);
}

#[test]
fn the_bytes_of_a_closed_context_read_nothing() {
  let _serial = serial();
  let at = buffer_of(&[1, 2, 3]);
  // SAFETY: the host of the tests, and the value of a buffer.
  let (status, _) = call(&api::__WEB0_FN_STASH_BUF, &[u32_slot(4)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(
    unsafe { call(&api::__WEB0_FN_STASH_BUF_LEN, &[]).1.u.u32 },
    4
  );
  let (status, _) = call(&api::__WEB0_FN_STASH_PIN, &[value_slot(buf_word(at))]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(
    unsafe { call(&api::__WEB0_FN_STASH_PIN_LEN, &[]).1.u.u32 },
    3
  );
  assert_eq!(pinned_count(), 1);
  let unpins = lock_state().unpin_calls;

  close_context();

  // The values of the plugin outlived the context: they read no bytes, and the
  // drop of the pin leaves it to the close.
  assert_eq!(
    unsafe { call(&api::__WEB0_FN_STASH_BUF_LEN, &[]).1.u.u32 },
    0
  );
  assert_eq!(
    unsafe { call(&api::__WEB0_FN_STASH_PIN_LEN, &[]).1.u.u32 },
    0
  );
  assert_eq!(pinned_count(), 0);
  assert_eq!(lock_state().unpin_calls, unpins);
  // The values of the plugin still name the dead block; the next call of the
  // tests needs a context of its own.
  reopen_context();
}

#[test]
fn a_value_dropped_in_another_context_leaves_its_allocation_to_the_close() {
  let _serial = serial();
  let aborts = lock_state().abort_calls;
  let (status, _) = call(&api::__WEB0_FN_STASH_BUF, &[u32_slot(2)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  // A second context of the tests is another env: the value is dropped there,
  // which the drop of the allocation does not accept.
  let other = 0x1000 as *mut Env;
  let (status, _) = call_at(&api::__WEB0_FN_DROP_STASH_BUF, &[], other);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(lock_state().abort_calls, aborts);
  assert!(lock_state().pending_li.iter().any(|entry| entry.used));
  // The close of the context frees what the other context left.
  close_context();
  assert!(lock_state().pending_li.iter().all(|entry| !entry.used));
  reopen_context();
}

#[test]
fn an_async_descriptor_carries_the_future_tag() {
  let _serial = serial();
  let desc = &api::__WEB0_FN_ASYNC_ADD;
  assert_eq!(desc.ret_tag, raw::TAG_FUTURE);
  assert_eq!(desc.argc, 2);
  assert_eq!(
    unsafe { slice::from_raw_parts(desc.arg_tag_li, 2) },
    [raw::TAG_U32, raw::TAG_U32]
  );
  let names = unsafe { slice::from_raw_parts(desc.arg_name_li, 2) };
  assert_eq!(
    names
      .iter()
      .map(|ptr| unsafe { CStr::from_ptr(*ptr) }.to_str().expect("UTF-8"))
      .collect::<Vec<_>>(),
    ["a", "b"]
  );
  // A pinned buffer crosses as a value of the call, which the entry pins.
  let pinned = &api::__WEB0_FN_ASYNC_PIN_SUM;
  assert_eq!(pinned.ret_tag, raw::TAG_FUTURE);
  assert_eq!(unsafe { *pinned.arg_tag_li }, raw::TAG_VALUE);
}

#[test]
fn an_async_function_answers_a_promise_at_once() {
  let _serial = serial();
  let (polls, drops) = {
    let state = lock_state();
    (state.future_polls, state.future_drops)
  };
  let promise = call_future(&api::__WEB0_FN_ASYNC_ADD, &[u32_slot(2), u32_slot(40)]);
  match promise_at(promise.at) {
    Promise::Resolved(ret) => {
      assert_eq!(ret.tag, raw::TAG_U32);
      assert_eq!(ret.u32(), 42);
    }
    Promise::Pending | Promise::Rejected(_) => panic!("the promise resolved"),
  }
  // One poll and one drop, with no wake: the entry settled the promise.
  assert_eq!(lock_state().future_polls, polls + 1);
  assert_eq!(lock_state().future_drops, drops + 1);
  assert!(take_wakes().is_empty());
}

#[test]
fn a_pending_future_is_polled_again_when_its_waker_fires() {
  let _serial = serial();
  let drops = lock_state().future_drops;
  let promise = call_future(&api::__WEB0_FN_ASYNC_YIELD, &[]);
  assert!(matches!(promise_at(promise.at), Promise::Pending));
  // The first poll left the future pending and woke the context once.
  let wakes = take_wakes();
  assert_eq!(wakes, [promise.id]);
  let polls = lock_state().future_polls;
  poll_wakes_of(wakes);
  match promise_at(promise.at) {
    Promise::Resolved(ret) => {
      assert_eq!(ret.tag, raw::TAG_U32);
      assert_eq!(ret.u32(), 7);
    }
    Promise::Pending | Promise::Rejected(_) => panic!("the promise resolved"),
  }
  assert_eq!(lock_state().future_polls, polls + 1);
  assert_eq!(lock_state().future_drops, drops + 1);
  // A waker of the future that settled names nothing.
  unsafe { wake_waker(promise.id) };
  poll_wakes();
  assert_eq!(lock_state().future_polls, polls + 1);
}

#[test]
fn an_error_of_a_future_rejects_the_promise() {
  let _serial = serial();
  let drops = lock_state().future_drops;
  let promise = call_future(&api::__WEB0_FN_ASYNC_FAIL, &[]);
  match promise_at(promise.at) {
    Promise::Rejected(thrown) => {
      assert_eq!(thrown.kind, raw::ERR_KIND_TYPE);
      assert_eq!(thrown.message, "no future");
    }
    Promise::Pending | Promise::Resolved(_) => panic!("the promise rejected"),
  }
  // The allocation went with the rejection, once.
  assert_eq!(lock_state().future_drops, drops + 1);
}

#[test]
fn a_pinned_buffer_crosses_an_await() {
  let _serial = serial();
  let at = buffer_of(&[1, 2, 3]);
  let promise = call_future(&api::__WEB0_FN_ASYNC_PIN_SUM, &[value_slot(buf_word(at))]);
  assert!(matches!(promise_at(promise.at), Promise::Pending));
  // The pin is the one the entry took, and it outlives the call.
  assert_eq!(pinned_count(), 1);
  poll_wakes_of(take_wakes());
  match promise_at(promise.at) {
    Promise::Resolved(ret) => {
      assert_eq!(ret.tag, raw::TAG_U64);
      assert_eq!(ret.u64(), 6);
    }
    Promise::Pending | Promise::Rejected(_) => panic!("the promise resolved"),
  }
  // The future dropped the pin with it, on the thread of the context.
  assert_eq!(pinned_count(), 0);
}

#[test]
fn the_close_of_a_context_drops_a_pinned_future() {
  let _serial = serial();
  let at = buffer_of(&[1, 2]);
  let (drops, unpins) = {
    let state = lock_state();
    (state.future_drops, state.unpin_calls)
  };
  let promise = call_future(&api::__WEB0_FN_ASYNC_PIN_SUM, &[value_slot(buf_word(at))]);
  assert!(matches!(promise_at(promise.at), Promise::Pending));
  assert_eq!(pinned_count(), 1);
  take_wakes();
  // The context closes: its bytes die, the host drops the futures it still
  // polls, and the pin goes with the table of the bytes.
  close_context();
  close_futures();
  assert_eq!(lock_state().future_drops, drops + 1);
  assert_eq!(pinned_count(), 0);
  // The drop of the future ran where the bytes were gone already: it leaves
  // the pin to the close of the context.
  assert_eq!(lock_state().unpin_calls, unpins);
  reopen_context();
}

#[test]
fn work_of_the_pool_comes_back_through_the_waker() {
  let _serial = serial();
  let spawns = lock_state().spawn_calls;
  let (sender, receiver) = channel();
  api::GATE.with(|gate| *gate.borrow_mut() = Some(receiver));
  let promise = call_future(&api::__WEB0_FN_ASYNC_GATED, &[]);
  // The work went to a thread, and the entry answered at once.
  assert!(matches!(promise_at(promise.at), Promise::Pending));
  assert_eq!(lock_state().spawn_calls, spawns + 1);
  sender.send(41).expect("the work of the pool");
  join_threads();
  // The thread woke the context once the result was there.
  let wakes = take_wakes();
  assert_eq!(wakes, [promise.id]);
  poll_wakes_of(wakes);
  match promise_at(promise.at) {
    Promise::Resolved(ret) => {
      assert_eq!(ret.tag, raw::TAG_U32);
      assert_eq!(ret.u32(), 41);
    }
    Promise::Pending | Promise::Rejected(_) => panic!("the promise resolved"),
  }
}

#[test]
fn a_future_dropped_before_its_work_ends_wakes_nothing() {
  let _serial = serial();
  let (sender, receiver) = channel();
  api::GATE.with(|gate| *gate.borrow_mut() = Some(receiver));
  let promise = call_future(&api::__WEB0_FN_ASYNC_GATED, &[]);
  assert!(matches!(promise_at(promise.at), Promise::Pending));
  // The context closes, and the host drops the future while the work runs.
  close_context();
  close_futures();
  take_wakes();
  sender.send(5).expect("the work of the pool");
  join_threads();
  assert!(take_wakes().is_empty());
  reopen_context();
}

#[test]
fn a_refused_work_drops_the_closure_once() {
  let _serial = serial();
  let (dropped, drops) = {
    let state = lock_state();
    (
      api::CLOSURE_DROPPED.load(Ordering::SeqCst),
      state.future_drops,
    )
  };
  let threads = lock_state().thread_li.len();
  lock_state().refuse_spawn = true;
  let promise = call_future(&api::__WEB0_FN_ASYNC_COUNTED, &[]);
  lock_state().refuse_spawn = false;
  // The host refused the block: the SDK freed it and the closure with it, once.
  assert_eq!(api::CLOSURE_DROPPED.load(Ordering::SeqCst), dropped + 1);
  assert_eq!(lock_state().future_drops, drops + 1);
  assert_eq!(lock_state().thread_li.len(), threads);
  match promise_at(promise.at) {
    Promise::Rejected(thrown) => {
      assert_eq!(thrown.kind, raw::ERR_KIND_ERROR);
      assert_eq!(thrown.message, "the host cannot run work off the thread");
    }
    Promise::Pending | Promise::Resolved(_) => panic!("the promise rejected"),
  }
}

#[cfg(panic = "unwind")]
#[test]
fn a_panic_of_the_future_rejects_the_promise() {
  let _serial = serial();
  let drops = lock_state().future_drops;
  let promise = call_future(&api::__WEB0_FN_ASYNC_PANIC, &[]);
  match promise_at(promise.at) {
    Promise::Rejected(thrown) => {
      assert_eq!(thrown.kind, raw::ERR_KIND_ERROR);
      assert_eq!(thrown.message, "the plugin panicked");
    }
    Promise::Pending | Promise::Resolved(_) => panic!("the promise rejected"),
  }
  // The block of the panicking future went with the rejection, once.
  assert_eq!(lock_state().future_drops, drops + 1);
}

#[cfg(panic = "unwind")]
#[test]
fn a_panic_of_the_conversion_rejects_the_promise() {
  let _serial = serial();
  let promise = call_future(&api::__WEB0_FN_ASYNC_PANIC_TOJS, &[]);
  match promise_at(promise.at) {
    Promise::Rejected(thrown) => {
      assert_eq!(thrown.kind, raw::ERR_KIND_ERROR);
      assert_eq!(thrown.message, "the plugin panicked");
    }
    Promise::Pending | Promise::Resolved(_) => panic!("the promise rejected"),
  }
}

#[test]
fn a_pending_poll_with_an_exception_rejects_the_promise() {
  let _serial = serial();
  let (sender, receiver) = channel();
  api::GATE.with(|gate| *gate.borrow_mut() = Some(receiver));
  let promise = call_future(&api::__WEB0_FN_ASYNC_GATED, &[]);
  assert!(matches!(promise_at(promise.at), Promise::Pending));
  take_wakes();
  // A poll the plugin left PENDING with an exception on the env is no pending
  // future: the host rejects and drops it, as the real host does.
  let drops = lock_state().future_drops;
  lock_state().thrown = Some(Thrown {
    kind: raw::ERR_KIND_ERROR,
    message: "late".into(),
    class: String::new(),
    code: None,
  });
  poll_future_at(promise.at);
  match promise_at(promise.at) {
    Promise::Rejected(thrown) => assert_eq!(thrown.message, "late"),
    Promise::Pending | Promise::Resolved(_) => panic!("the promise rejected"),
  }
  assert_eq!(lock_state().future_drops, drops + 1);
  // The work of the pool finds its future gone and wakes nothing.
  sender.send(3).expect("the work of the pool");
  join_threads();
  assert!(take_wakes().is_empty());
}

/// Whether the call of `token` was cancelled by the plugin.
fn is_cancelled(token: u64) -> bool {
  lock_state()
    .call_li
    .iter()
    .flatten()
    .find(|call| call.id == token)
    .is_some_and(|call| matches!(call.state, CallState::Cancelled))
}

#[test]
fn a_drop_that_panics_stays_inside_the_guard() {
  let _serial = serial();
  install();
  register();
  reset_window();
  // The drop of a resource goes through the generated drop of the ABI, which
  // catches the panic; the test thread reads the value of the drop after it.
  let (status, ret) = call(&api::__WEB0_FN_MAKE_BOMB, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  finalize_res(res_at(unsafe { ret.u.val }));
  // The drop of a closure holds a value whose drop panics, and the closure
  // drop catches it the same way.
  let (status, ret) = call(&api::__WEB0_FN_MAKE_BOMB_FN, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let Some(Value::Fn(at)) = value_of(unsafe { ret.u.val }) else {
    panic!("the answer is a function");
  };
  finalize_closure(at);
}

#[test]
fn an_unknown_caller_kind_is_no_abi() {
  let _serial = serial();
  install();
  reset_window();
  lock_state().caller_kind = 99;
  let (status, _) = call(&api::__WEB0_FN_WHO, &[]);
  lock_state().caller_kind = raw::CALLER_PAGE;
  assert_eq!(status, raw::THROW);
  assert_eq!(
    thrown().message,
    "the plugin and this client do not share an ABI"
  );
}

#[test]
fn the_host_fills_the_identity_and_the_capabilities() {
  let _serial = serial();
  install();
  reset_window();
  let (status, ret) = call(&api::__WEB0_FN_WHO, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(text_of(&ret), "https://test");

  lock_state().cap_bits = raw::WINCAP_MULTI_WINDOW | raw::WINCAP_SHOW_HIDE;
  let (status, ret) = call(&api::__WEB0_FN_CAP_BITS, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(unsafe { ret.u.u32 }, 1 | (1 << 1));
}

#[test]
fn a_window_call_round_trips_through_the_ui_thread() {
  let _serial = serial();
  install();
  reset_window();
  let promise = call_future(&api::__WEB0_FN_OPEN_WINDOW, &[]);
  // The first poll handed the operation to the host and waits for its waker.
  assert!(matches!(promise_at(promise.at), Promise::Pending));
  assert_eq!(take_ops(), ["create"]);
  let token = pending_token();
  complete_call(token, raw::OK);
  poll_wakes();
  match promise_at(promise.at) {
    Promise::Resolved(settled) => assert_eq!(settled.u64(), 5),
    Promise::Pending | Promise::Rejected(_) => panic!("the promise resolved"),
  }
  // The result left the slot of the host when the plugin took it.
  assert!(pending_tokens().is_empty());
}

#[test]
fn two_calls_of_one_future_take_their_results_in_order() {
  let _serial = serial();
  install();
  reset_window();
  let promise = call_future(&api::__WEB0_FN_SHOW_AND_BOUNDS, &[i64_slot(5)]);
  assert!(matches!(promise_at(promise.at), Promise::Pending));
  assert_eq!(take_ops(), ["show"]);
  complete_call(pending_token(), raw::OK);
  poll_wakes();
  // The future moved on to the second call once the first took its result.
  assert_eq!(take_ops(), ["bounds_get"]);
  complete_call(pending_token(), raw::OK);
  poll_wakes();
  match promise_at(promise.at) {
    Promise::Resolved(settled) => assert_eq!(settled.u32(), 800),
    Promise::Pending | Promise::Rejected(_) => panic!("the promise resolved"),
  }
}

#[test]
fn a_refused_window_call_rejects_with_its_error() {
  let _serial = serial();
  install();
  reset_window();
  // The UI thread refuses the operation: the plugin hears it on the first
  // poll, with no call to take.
  lock_state().next_error = Some(raw::ERR_NOT_ALLOWED);
  let promise = call_future(&api::__WEB0_FN_OPEN_WINDOW, &[]);
  match promise_at(promise.at) {
    Promise::Rejected(thrown) => {
      assert_eq!(thrown.message, "the call was refused");
    }
    Promise::Pending | Promise::Resolved(_) => panic!("the promise rejected"),
  }
  assert!(pending_tokens().is_empty());
}

#[test]
fn a_dropped_future_cancels_its_call() {
  let _serial = serial();
  install();
  reset_window();
  let promise = call_future(&api::__WEB0_FN_OPEN_WINDOW, &[]);
  let token = pending_token();
  // The future goes, as a context that closes or a call that is let go: the
  // slot is cancelled and a late result names nothing.
  finish_future(promise.at);
  assert!(is_cancelled(token));
  let mut slot = raw::CallResult {
    abi_version: raw::ABI_VERSION,
    struct_size: size_of::<raw::CallResult>() as u32,
    status: raw::OK,
    code: 0,
    window_id: 0,
    generation: 0,
    cap: 0,
    subscription: 0,
    state: raw::WindowState::default(),
    message: raw::Str {
      data: ptr::null(),
      len: 0,
    },
  };
  assert_eq!(
    unsafe { call_take(env(), token, &mut slot) },
    raw::ERR_CLOSED
  );
}

#[test]
fn work_of_the_ui_thread_comes_back() {
  let _serial = serial();
  install();
  reset_window();
  let promise = call_future(&api::__WEB0_FN_UI_SUM, &[u32_slot(1)]);
  assert!(matches!(promise_at(promise.at), Promise::Pending));
  assert_eq!(take_ops(), ["ui_post"]);
  // The UI thread runs the closure, then the call completes with what it
  // answered.
  run_ui_tasks();
  poll_wakes();
  match promise_at(promise.at) {
    Promise::Resolved(settled) => assert_eq!(settled.u32(), 2),
    Promise::Pending | Promise::Rejected(_) => panic!("the promise resolved"),
  }
}

#[test]
fn a_ui_task_that_never_ran_frees_on_its_thread() {
  let _serial = serial();
  install();
  reset_window();
  let promise = call_future(&api::__WEB0_FN_UI_SUM, &[u32_slot(1)]);
  let token = pending_token();
  finish_future(promise.at);
  assert!(is_cancelled(token));
  // The task never ran, and the host freed its block where the cancel came
  // from, exactly once.
  assert!(lock_state().ui_li.iter().all(|task| task.cancelled));
  assert!(pending_tokens().is_empty());
}

#[test]
fn a_subscription_hears_events_until_it_is_dropped() {
  let _serial = serial();
  install();
  reset_window();
  let closed = api::CLOSURE_DROPPED.load(Ordering::SeqCst);
  let (status, ret) = call(&api::__WEB0_FN_WATCH, &[i64_slot(5)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_U64);
  let sub = unsafe { ret.u.u64 };
  assert_ne!(sub, 0);
  deliver_event(sub);
  assert_eq!(api::WATCHED.load(Ordering::SeqCst), 1);
  // The plugin stops the subscription: the data goes once, and an event that
  // follows reaches nothing.
  let (status, _) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(sub)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  deliver_event(sub);
  assert_eq!(api::WATCHED.load(Ordering::SeqCst), 1);
  assert_eq!(
    api::CLOSURE_DROPPED.load(Ordering::SeqCst),
    closed + 1,
    "the data of the subscription went once"
  );
}

#[test]
fn a_refused_unsubscribe_reaches_the_entry() {
  let _serial = serial();
  install();
  reset_window();
  let (status, ret) = call(&api::__WEB0_FN_WATCH, &[i64_slot(5)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let sub = unsafe { ret.u.u64 };
  // The UI thread refuses the unsubscribe: the entry throws the text of the
  // status, and the subscription stays with the host.
  lock_state().next_error = Some(raw::ERR_STATE);
  let (status, _) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(sub)]);
  assert_eq!(status, raw::THROW);
  assert_eq!(thrown().message, "the call is not possible now");
  deliver_event(sub);
  assert_eq!(api::WATCHED.load(Ordering::SeqCst), 1);
  let (status, _) = call(&api::__WEB0_FN_UNWATCH, &[u64_slot(sub)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
}

#[test]
fn a_refused_subscription_lets_its_data_go_once() {
  let _serial = serial();
  install();
  reset_window();
  lock_state().next_error = Some(raw::ERR_NOT_ALLOWED);
  let closed = api::CLOSURE_DROPPED.load(Ordering::SeqCst);
  let (status, _) = call(&api::__WEB0_FN_WATCH, &[i64_slot(5)]);
  assert_eq!(status, raw::THROW);
  assert_eq!(api::CLOSURE_DROPPED.load(Ordering::SeqCst), closed + 1);
  assert!(lock_state().sub_li.is_empty());
}

#[test]
fn an_old_host_table_answers_abi_without_reading_past_its_end() {
  let _serial = serial();
  let full = install();
  register();
  reset_window();
  // The table of 0x00010005 ends at the pool of the threads: the window group
  // was appended after it.
  let end = raw::field_end::<raw::SpawnBlocking>(offset_of!(Host, spawn_blocking));
  // Words, so the table is aligned as the host makes it: the prefix of the
  // table of the tests, which is the one of an old host.
  let mut words = vec![0u64; end / size_of::<u64>()].into_boxed_slice();
  // SAFETY: the allocation holds `end` bytes of the table of the tests.
  unsafe {
    ptr::copy_nonoverlapping(
      (full as *const Host).cast::<u8>(),
      words.as_mut_ptr().cast::<u8>(),
      end,
    );
    let short = words.as_mut_ptr().cast::<Host>();
    (*short).abi_version = 0x0001_0005;
    (*short).struct_size = end as u32;
  }
  let short = words.as_mut_ptr().cast::<Host>();
  // SAFETY: the tests of the file run one at a time, and the guard puts the
  // table of the tests back even where the assertion below fails.
  let old = unsafe { swap_host(short) };
  struct Restore(*const Host);
  impl Drop for Restore {
    fn drop(&mut self) {
      // SAFETY: the table of the tests is the one that was there before.
      unsafe { swap_host(self.0) };
    }
  }
  let _restore = Restore(old);
  let (status, _) = call(&api::__WEB0_FN_WHO, &[]);
  let thrown = thrown();
  assert_eq!(status, raw::THROW);
  assert_eq!(
    thrown.message,
    "the plugin and this client do not share an ABI"
  );
}

/// The slot of a function of the page, as an argument of a call.
fn fn_slot(word: raw::Value) -> Slot {
  Slot {
    tag: raw::TAG_FN,
    u: SlotU { val: word },
  }
}

/// The word of the function `make_answer` makes: a closure of the fake host.
fn closure_word() -> raw::Value {
  register();
  let (status, ret) = call(&api::__WEB0_FN_MAKE_ANSWER, &[u32_slot(11)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_VALUE);
  unsafe { ret.u.val }
}

/// A counter JS owns, as the word of its wrapper.
fn counter_for(value: u32) -> raw::Value {
  register();
  let (status, ret) = call(&api::__WEB0_FN_MAKE_COUNTER, &[u32_slot(value)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_VALUE);
  unsafe { ret.u.val }
}

/// The method `name` of the type `type_id`, as the registration handed it over.
fn method_of(type_id: usize, name: &str) -> MethodEntry {
  lock_state()
    .method_li
    .iter()
    .find(|method| method.type_id == type_id && method.name == name)
    .cloned()
    .unwrap_or_else(|| panic!("the method {name} is registered"))
}

#[test]
fn a_function_of_the_page_is_called_with_this_and_the_arguments() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let fn_word = closure_word();
  let calls = lock_state().value_calls;
  let this = push(Value::Obj(BTreeMap::new()));
  let (status, ret) = call(
    &api::__WEB0_FN_CALL_FN,
    &[fn_slot(fn_word), value_slot(this), u32_slot(3), u32_slot(4)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  // The closure answers the number it closed over, whatever the arguments.
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 11));
  let state = lock_state();
  assert_eq!(state.value_calls, calls + 1);
  assert!(matches!(state.last_this, Some(Value::Obj(_))));
}

#[test]
fn a_function_of_the_page_that_throws_leaves_the_exception_pending() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let (status, answer) = call(&api::__WEB0_FN_MAKE_FAILING, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let fn_word = unsafe { answer.u.val };
  let (status, _) = call(&api::__WEB0_FN_CALL_FN_NONE, &[fn_slot(fn_word)]);
  // The exception of the page is the one of the call: the plugin answers THROW
  // with the text the host left in the channel.
  assert_eq!(status, raw::THROW);
  let error = thrown();
  assert_eq!(error.kind, raw::ERR_KIND_TYPE);
  assert_eq!(error.message, "the page failed");
}

#[test]
fn an_undefined_answer_of_the_page_is_no_value() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let (status, answer) = call(&api::__WEB0_FN_MAKE_VOID, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let fn_word = unsafe { answer.u.val };
  // The host leaves the empty slot and answers OK, as the host of a page does;
  // the type of the plugin decides that nothing is no `u32`.
  let (status, _) = call(&api::__WEB0_FN_CALL_FN_NONE, &[fn_slot(fn_word)]);
  assert_eq!(status, raw::THROW);
  let error = thrown();
  assert_eq!(error.kind, raw::ERR_KIND_TYPE);
  assert_eq!(error.message, "the function answered nothing");
}

#[test]
fn a_refused_channel_call_frees_its_block_once() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let drops = desc_drops();
  let fn_word = closure_word();
  let (status, _) = call(&api::__WEB0_FN_STASH_CHANNEL, &[fn_slot(fn_word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let probes = api::PROBE_DROPPED.load(Ordering::SeqCst);
  lock_state().refuse_channel_call = true;
  // The host refuses the call without taking the block: the plugin frees the
  // arguments once, and the promise rejects.
  let promise = call_future(&api::__WEB0_FN_STASHED_PROBE, &[]);
  assert_eq!(api::PROBE_DROPPED.load(Ordering::SeqCst), probes + 1);
  assert_eq!(desc_drops(), drops);
  assert_eq!(channel_call_count(), 0);
  assert!(matches!(promise_at(promise.at), Promise::Rejected(_)));
  lock_state().refuse_channel_call = false;
  call(&api::__WEB0_FN_DROP_STASHED_CHANNEL, &[]);
}

#[test]
fn a_kept_function_is_read_by_its_handle_and_called() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let fn_word = closure_word();
  let (status, ret) = call(
    &api::__WEB0_FN_KEEP_AND_CALL,
    &[fn_slot(fn_word), u32_slot(2)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_U32);
}

#[test]
fn a_channel_carries_a_call_back_to_the_thread_of_the_function() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let drops = desc_drops();
  let fn_word = closure_word();
  let (status, id) = call(&api::__WEB0_FN_STASH_CHANNEL, &[fn_slot(fn_word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(id.tag, raw::TAG_U64);
  assert_ne!(unsafe { id.u.u64 }, 0, "the host keeps the function");
  // The future posts the call on its first poll, and waits for the run.
  let promise = call_future(&api::__WEB0_FN_STASHED_SUM, &[u32_slot(1), u32_slot(2)]);
  assert_eq!(channel_call_count(), 1);
  assert!(matches!(promise_at(promise.at), Promise::Pending));
  // The sequence of the context runs the call, drops the descriptor once and
  // wakes the future.
  run_channel_calls();
  assert_eq!(desc_drops(), drops + 1);
  poll_wakes();
  match promise_at(promise.at) {
    Promise::Resolved(value) => assert_eq!(value.u32(), 11),
    Promise::Pending | Promise::Rejected(_) => panic!("the promise settled"),
  }
  call(&api::__WEB0_FN_DROP_STASHED_CHANNEL, &[]);
}

#[test]
fn a_channel_emit_posts_a_call_that_wakes_nothing() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let drops = desc_drops();
  let calls = {
    let state = lock_state();
    state.value_calls
  };
  let fn_word = closure_word();
  let (status, _) = call(&api::__WEB0_FN_STASH_CHANNEL, &[fn_slot(fn_word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let (status, _) = call(&api::__WEB0_FN_EMIT_STASHED, &[u32_slot(5)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(channel_call_count(), 1);
  run_channel_calls();
  assert_eq!(desc_drops(), drops + 1);
  assert_eq!(lock_state().value_calls, calls + 1);
  call(&api::__WEB0_FN_DROP_STASHED_CHANNEL, &[]);
}

#[test]
fn a_channel_emit_from_another_thread_reaches_the_context() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let fn_word = closure_word();
  let (status, _) = call(&api::__WEB0_FN_STASH_CHANNEL, &[fn_slot(fn_word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let (status, _) = call(&api::__WEB0_FN_EMIT_FROM_THREAD, &[]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  // The post came from the thread, and the call runs on the sequence.
  assert_eq!(channel_call_count(), 1);
  run_channel_calls();
  call(&api::__WEB0_FN_DROP_STASHED_CHANNEL, &[]);
}

#[test]
fn a_channel_drop_cancels_its_calls_and_answers_closed() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let drops = desc_drops();
  let fn_word = closure_word();
  let (status, id) = call(&api::__WEB0_FN_STASH_CHANNEL, &[fn_slot(fn_word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(id.tag, raw::TAG_U64);
  let id = unsafe { id.u.u64 };
  let (status, _) = call(&api::__WEB0_FN_EMIT_STASHED, &[u32_slot(5)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  // The host lets the channel go with its call queued, as the last clone of
  // the plugin would: the descriptor drops once, and the call never reaches
  // the function.
  unsafe { channel_drop(id) };
  assert_eq!(desc_drops(), drops + 1);
  assert_eq!(channel_call_count(), 0);
  let (status, _) = call(&api::__WEB0_FN_EMIT_STASHED, &[u32_slot(6)]);
  assert_eq!(status, raw::THROW);
  assert_eq!(thrown().message, "the resource is closed");
  call(&api::__WEB0_FN_DROP_STASHED_CHANNEL, &[]);
}

#[test]
fn the_close_of_a_context_cancels_the_channel_calls() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let drops = desc_drops();
  let fn_word = closure_word();
  let (status, _) = call(&api::__WEB0_FN_STASH_CHANNEL, &[fn_slot(fn_word)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let (status, _) = call(&api::__WEB0_FN_EMIT_STASHED, &[u32_slot(5)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  // The close of the context drops the calls that did not run, once each.
  close_channels();
  assert_eq!(desc_drops(), drops + 1);
  assert_eq!(channel_call_count(), 0);
  let (status, _) = call(&api::__WEB0_FN_EMIT_STASHED, &[u32_slot(6)]);
  assert_eq!(status, raw::THROW);
  call(&api::__WEB0_FN_DROP_STASHED_CHANNEL, &[]);
}

#[test]
fn a_method_is_an_entry_with_the_receiver_first() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let type_id = api::__WEB0_OBJ_COUNTER.type_id as usize;
  // The registration handed the methods over with the receiver of arg 0, and
  // the declared argument after it.
  let add = method_of(type_id, "add");
  assert_eq!(add.arg_tag_li, vec![raw::TAG_RES, raw::TAG_U32]);
  assert_eq!(add.ret_tag, raw::TAG_U32);
  assert!(add.entry as usize != 0);
  let get = method_of(type_id, "get");
  assert_eq!(get.arg_tag_li, vec![raw::TAG_RES]);
  let counter = counter_for(4);
  let (status, ret) = call(
    &api::__WEB0_METHOD_COUNTER_ADD,
    &[res_slot(counter), u32_slot(3)],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 7));
  let (status, ret) = call(&api::__WEB0_METHOD_COUNTER_GET, &[res_slot(counter)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 7));
  // The rest of the arguments starts after the receiver.
  let rest = method_of(type_id, "count_rest");
  assert_eq!(rest.arg_tag_li, vec![raw::TAG_RES, raw::TAG_VALUE]);
  let (status, ret) = call(
    &api::__WEB0_METHOD_COUNTER_COUNT_REST,
    &[
      res_slot(counter),
      value_slot(push(Value::None)),
      value_slot(push(Value::None)),
      value_slot(push(Value::None)),
    ],
  );
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 3));
  // The error of a method is the error of a function.
  let (status, _) = call(&api::__WEB0_METHOD_COUNTER_FAIL, &[res_slot(counter)]);
  assert_eq!(status, raw::THROW);
  let error = thrown();
  assert_eq!(error.kind, raw::ERR_KIND_TYPE);
  assert_eq!(error.message, "no value");
  // A receiver of another type is refused: the entry of the method is no
  // caller of `add` with a meter.
  let meter = meter_for(3);
  let (status, _) = call(
    &api::__WEB0_METHOD_COUNTER_ADD,
    &[res_slot(meter), u32_slot(1)],
  );
  assert_eq!(status, raw::THROW);
  assert_eq!(thrown().kind, raw::ERR_KIND_TYPE);
}

#[test]
fn a_mut_borrow_held_across_a_callback_refuses_the_nested_borrow() {
  let _serial = serial();
  install();
  register();
  reset_window();
  let counter = counter_for(4);
  let fn_word = closure_word();
  let entry = api::__WEB0_METHOD_COUNTER_GET
    .entry
    .expect("the entry of get");
  set_value_call_override(entry, counter);
  let (status, _) = call(
    &api::__WEB0_FN_BUMP_THROUGH,
    &[res_slot(counter), fn_slot(fn_word), u32_slot(3)],
  );
  clear_value_call_override();
  // The outer call holds the exclusive borrow for the whole nested call: the
  // borrow of the counter inside it is refused, and the value is not aliased.
  assert_eq!(status, raw::THROW);
  let error = thrown();
  assert_eq!(error.kind, raw::ERR_KIND_TYPE);
  assert!(
    error.message.ends_with("the resource is borrowed"),
    "{}",
    error.message
  );
  // The borrow of the outer call went with it: the next call reads the value
  // the callback left.
  let (status, ret) = call(&api::__WEB0_METHOD_COUNTER_GET, &[res_slot(counter)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 7));
}

#[test]
fn an_old_host_answers_abi_to_the_callbacks_of_the_page() {
  let _serial = serial();
  let full = install();
  register();
  reset_window();
  // The table of 0x00010006 ends at the windows: the callbacks and the channels
  // were appended after it.
  let end = raw::field_end::<raw::CallCancel>(offset_of!(Host, call_cancel));
  let mut words = vec![0u64; end / size_of::<u64>()].into_boxed_slice();
  // SAFETY: the allocation holds `end` bytes of the table of the tests.
  unsafe {
    ptr::copy_nonoverlapping(
      (full as *const Host).cast::<u8>(),
      words.as_mut_ptr().cast::<u8>(),
      end,
    );
    let short = words.as_mut_ptr().cast::<Host>();
    (*short).abi_version = 0x0001_0006;
    (*short).struct_size = end as u32;
  }
  let short = words.as_mut_ptr().cast::<Host>();
  // SAFETY: the tests run one at a time, and the guard puts the table back.
  let old = unsafe { swap_host(short) };
  struct Restore(*const Host);
  impl Drop for Restore {
    fn drop(&mut self) {
      // SAFETY: the table of the tests is the one that was there before.
      unsafe { swap_host(self.0) };
    }
  }
  let _restore = Restore(old);
  let (status, _) = call(&api::__WEB0_FN_CALL_FN_NONE, &[fn_slot(1)]);
  assert_eq!(status, raw::THROW);
  assert_eq!(
    thrown().message,
    "the plugin and this client do not share an ABI"
  );
}

#[test]
fn the_message_and_code_of_the_host_reach_the_error() {
  let _serial = serial();
  install();
  reset_window();
  let promise = call_future(&api::__WEB0_FN_OPEN_WINDOW, &[]);
  let token = pending_token();
  let mut result = empty_result();
  result.status = raw::ERR_NOT_ALLOWED;
  result.code = 7;
  result.message = "the policy refused it".into();
  complete_call_result(token, result);
  poll_wakes();
  match promise_at(promise.at) {
    Promise::Rejected(thrown) => {
      assert_eq!(thrown.message, "the policy refused it");
      assert_eq!(thrown.code, Some(7));
    }
    Promise::Pending | Promise::Resolved(_) => panic!("the promise rejected"),
  }
}

#[test]
fn the_title_of_a_window_round_trips_through_the_message() {
  let _serial = serial();
  install();
  reset_window();
  // The read answers the message of the result, which the host of the test
  // fills with the text the text operations wrote.
  let promise = call_future(&api::__WEB0_FN_WINDOW_TITLE, &[i64_slot(5)]);
  assert_eq!(take_ops(), ["title_get"]);
  complete_call(pending_token(), raw::OK);
  poll_wakes();
  match promise_at(promise.at) {
    Promise::Resolved(settled) => assert_eq!(settled.u32(), 0),
    Promise::Pending | Promise::Rejected(_) => panic!("the promise resolved"),
  }
  // The write carries its text, and the read after it answers it back.
  let promise = call_future(&api::__WEB0_FN_SET_TITLE, &[i64_slot(5), str_slot("pet")]);
  assert_eq!(take_ops(), ["title_set"]);
  assert_eq!(lock_state().title, "pet");
  complete_call(pending_token(), raw::OK);
  poll_wakes();
  assert!(matches!(promise_at(promise.at), Promise::Resolved(_)));
  let promise = call_future(&api::__WEB0_FN_WINDOW_TITLE, &[i64_slot(5)]);
  complete_call(pending_token(), raw::OK);
  poll_wakes();
  match promise_at(promise.at) {
    Promise::Resolved(settled) => assert_eq!(settled.u32(), 3),
    Promise::Pending | Promise::Rejected(_) => panic!("the promise resolved"),
  }
}

#[test]
fn the_window_operations_of_1303_map_to_their_calls() {
  let _serial = serial();
  install();
  reset_window();
  for (fn_at, op) in [
    (&api::__WEB0_FN_WINDOW_FOCUS, "focus"),
    (&api::__WEB0_FN_WINDOW_MINIMIZE, "minimize"),
    (&api::__WEB0_FN_WINDOW_MAXIMIZE, "maximize"),
    (&api::__WEB0_FN_WINDOW_RESTORE, "restore"),
  ] {
    let promise = call_future(fn_at, &[i64_slot(5)]);
    assert_eq!(take_ops(), [op], "{op}");
    complete_call(pending_token(), raw::OK);
    poll_wakes();
    assert!(
      matches!(promise_at(promise.at), Promise::Resolved(_)),
      "{op}"
    );
  }
}

#[test]
fn window_set_sends_the_bounds_the_title_and_the_shape() {
  let _serial = serial();
  install();
  reset_window();
  let promise = call_future(&api::__WEB0_FN_WINDOW_SET, &[i64_slot(5)]);
  assert_eq!(take_ops(), ["set"]);
  let state = lock_state();
  assert_eq!(state.set_bounds, (3, 4, 500, 400));
  assert_eq!(
    state.set_shape,
    (raw::SHAPE_TRANSPARENT, raw::SHAPE_TRANSPARENT)
  );
  assert_eq!(state.title, "pet");
  drop(state);
  complete_call(pending_token(), raw::OK);
  poll_wakes();
  assert!(matches!(promise_at(promise.at), Promise::Resolved(_)));
}

#[test]
fn the_create_ask_carries_the_shape_of_1303() {
  let _serial = serial();
  install();
  reset_window();
  let promise = call_future(&api::__WEB0_FN_OPEN_SHAPED_WINDOW, &[]);
  assert_eq!(take_ops(), ["create"]);
  let state = lock_state();
  assert_eq!(state.create_mode, raw::MODE_PET);
  assert_eq!(state.create_show, 0);
  assert_eq!(state.create_center, 1);
  assert_eq!(state.create_parent, 5);
  drop(state);
  complete_call(pending_token(), raw::OK);
  poll_wakes();
  assert!(matches!(promise_at(promise.at), Promise::Resolved(_)));
}

#[test]
fn a_refused_call_of_1303_maps_like_the_ones_of_1302() {
  let _serial = serial();
  install();
  reset_window();
  lock_state().next_error = Some(raw::ERR_UNSUPPORTED);
  let promise = call_future(&api::__WEB0_FN_WINDOW_FOCUS, &[i64_slot(5)]);
  match promise_at(promise.at) {
    Promise::Rejected(thrown) => {
      assert_eq!(thrown.message, "the platform cannot do that");
    }
    Promise::Pending | Promise::Resolved(_) => panic!("the promise rejected"),
  }
}

#[test]
fn the_events_of_1303_reach_a_subscription() {
  let _serial = serial();
  install();
  reset_window();
  let (status, ret) = call(&api::__WEB0_FN_WATCH, &[i64_slot(5)]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  let sub = unsafe { ret.u.u64 };
  for (kind, name) in [
    (raw::EVENT_READY, "ready"),
    (raw::EVENT_TITLE, "title"),
    (raw::EVENT_UNRESPONSIVE, "unresponsive"),
    (raw::EVENT_CLOSE, "close"),
  ] {
    deliver_event_kind(sub, kind);
    assert_eq!(api::WATCHED.load(Ordering::SeqCst), 1, "{name}");
    assert_eq!(api::LAST_KIND.load(Ordering::SeqCst), kind, "{name}");
    // The counter of the test starts over per delivery.
    let (status, _) = call(&api::__WEB0_FN_WATCH, &[i64_slot(5)]);
    assert_eq!(status, raw::OK);
  }
}

#[test]
fn a_host_of_0x00010007_answers_abi_to_the_windows_of_1303() {
  let _serial = serial();
  let full = install();
  register();
  reset_window();
  // The table of 0x00010007 ends at the callbacks and the channels: the
  // operations of 1303 were appended after them.
  let end = raw::field_end::<raw::AddMethod>(offset_of!(Host, add_method));
  let mut words = vec![0u64; end / size_of::<u64>()].into_boxed_slice();
  // SAFETY: the allocation holds `end` bytes of the table of the tests.
  unsafe {
    ptr::copy_nonoverlapping(
      (full as *const Host).cast::<u8>(),
      words.as_mut_ptr().cast::<u8>(),
      end,
    );
    let short = words.as_mut_ptr().cast::<Host>();
    (*short).abi_version = 0x0001_0007;
    (*short).struct_size = end as u32;
  }
  let short = words.as_mut_ptr().cast::<Host>();
  // SAFETY: the tests run one at a time, and the guard puts the table back.
  let old = unsafe { swap_host(short) };
  struct Restore(*const Host);
  impl Drop for Restore {
    fn drop(&mut self) {
      // SAFETY: the table of the tests is the one that was there before.
      unsafe { swap_host(self.0) };
    }
  }
  let _restore = Restore(old);
  let promise = call_future(&api::__WEB0_FN_WINDOW_FOCUS, &[i64_slot(5)]);
  match promise_at(promise.at) {
    Promise::Rejected(thrown) => {
      assert_eq!(
        thrown.message,
        "the plugin and this client do not share an ABI"
      );
    }
    Promise::Pending | Promise::Resolved(_) => panic!("the promise rejected"),
  }
}

// The fast call of 0307: the entries the tests call directly, with the
// options of the call that the host of the tests answers.

/// The options of one fast call of the tests, naming `isolate`.
fn fast_opts(isolate: *mut c_void) -> raw::FastApiCallbackOptions {
  raw::FastApiCallbackOptions {
    isolate,
    data: ptr::null_mut(),
  }
}

#[test]
fn a_fast_entry_answers_the_call() {
  let _serial = serial();
  install();
  register();
  let mut opts = fast_opts(fast_isolate());
  // SAFETY: the options name the isolate of a context of the tests.
  let got = unsafe { api::__web0_fast_fast_h(ptr::null(), 2.0, 40.0, &mut opts) };
  assert_eq!(got, 42);
  // The receiver of the call is read by none, and the answer crosses as the
  // scalar of the tag.
  let got = unsafe { api::__web0_fast_fast_assert(ptr::null(), 7.0, &mut opts) };
  assert_eq!(got, 7);
  // SAFETY: the options name the isolate of a context of the tests.
  unsafe { api::__web0_fast_fast_void(ptr::null(), 3.0, &mut opts) };
}

#[test]
fn a_fast_call_allocates_nothing_on_its_way() {
  let _serial = serial();
  install();
  register();
  let mut opts = fast_opts(fast_isolate());
  // The thread locals of the entry go up once: a second call reads them only.
  // SAFETY: the options name the isolate of a context of the tests.
  unsafe { api::__web0_fast_fast_h(ptr::null(), 1.0, 1.0, &mut opts) };
  let (_, allocations) = count_allocations(|| {
    // SAFETY: the options name the isolate of a context of the tests.
    unsafe { api::__web0_fast_fast_h(ptr::null(), 2.0, 40.0, &mut opts) }
  });
  assert_eq!(allocations, 0);
}

#[test]
fn the_text_of_a_fast_call_is_read_where_it_is() {
  let _serial = serial();
  install();
  register();
  let mut opts = fast_opts(fast_isolate());
  let text = b"hello";
  let string = raw::FastOneByteString {
    data: text.as_ptr(),
    len: u32::try_from(text.len()).expect("a length"),
  };
  // SAFETY: the string names the bytes of the test, which live for the call.
  let got = unsafe { api::__web0_fast_fast_len(ptr::null(), &string, &mut opts) };
  assert_eq!(got, 5);
  // An empty string crosses with no bytes at all.
  let empty = raw::FastOneByteString {
    data: ptr::null(),
    len: 0,
  };
  // SAFETY: the string names no bytes, and the length says so.
  let got = unsafe { api::__web0_fast_fast_len(ptr::null(), &empty, &mut opts) };
  assert_eq!(got, 0);
}

#[test]
fn the_latin1_of_a_fast_string_is_the_utf8_of_the_slow_call() {
  let _serial = serial();
  install();
  register();
  let mut opts = fast_opts(fast_isolate());
  // U+00A0 is one byte in the one byte form of V8, and two bytes in UTF-8.
  let bytes = [0x61u8, 0xa0, 0x62];
  let string = raw::FastOneByteString {
    data: bytes.as_ptr(),
    len: u32::try_from(bytes.len()).expect("a length"),
  };
  // SAFETY: the string names the bytes of the test, which live for the call.
  let fast = unsafe { api::__web0_fast_fast_len(ptr::null(), &string, &mut opts) };
  assert_eq!(fast, 4);
  // The same text crosses the slow entry as the UTF-8 bytes of the host.
  let (status, ret) = call(&api::__WEB0_FN_FAST_LEN, &[str_slot("a\u{a0}b")]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 4));
}

#[test]
fn a_narrow_argument_is_ranged_on_the_fast_path() {
  let _serial = serial();
  install();
  register();
  let mut opts = fast_opts(fast_isolate());
  // SAFETY: the wide value of the call is ranged in the entry.
  let got = unsafe { api::__web0_fast_fast_narrow(ptr::null(), 7.0, &mut opts) };
  assert_eq!(got, 7);
  // A value past the range of i8 throws, and the entry answers the default.
  let got = unsafe { api::__web0_fast_fast_narrow(ptr::null(), 300.0, &mut opts) };
  assert_eq!(got, 0);
  let thrown = thrown();
  assert_eq!(thrown.kind, raw::ERR_KIND_RANGE);
  assert_eq!(
    thrown.message,
    "fast_narrow: the argument \"v\" the number is out of the range of i8"
  );
}

#[test]
fn an_error_of_a_fast_call_answers_the_default_and_throws() {
  let _serial = serial();
  install();
  register();
  let mut opts = fast_opts(fast_isolate());
  // SAFETY: the options name the isolate of a context of the tests.
  let got = unsafe { api::__web0_fast_fast_fail(ptr::null(), 9.0, &mut opts) };
  assert_eq!(got, 0);
  let thrown = thrown();
  assert_eq!(thrown.kind, raw::ERR_KIND_ERROR);
  assert_eq!(thrown.message, "the fast call fails: 9");
}

#[test]
fn a_panic_of_a_fast_call_answers_the_default_and_throws() {
  let _serial = serial();
  install();
  register();
  let mut opts = fast_opts(fast_isolate());
  // SAFETY: the options name the isolate of a context of the tests.
  let got = unsafe { api::__web0_fast_fast_boom(ptr::null(), 1.0, &mut opts) };
  assert_eq!(got, 0);
  assert_eq!(thrown().message, "the plugin panicked");
}

#[test]
fn a_fast_call_without_a_context_answers_the_default_and_throws_nothing() {
  let _serial = serial();
  install();
  register();
  // The isolate of the call names no context of the tests, as the isolate of
  // the main script names none that imported the plugin.
  let mut opts = fast_opts(ptr::null_mut());
  lock_state().thrown = None;
  // SAFETY: the options name no context, which the entry reads only.
  let got = unsafe { api::__web0_fast_fast_h(ptr::null(), 1.0, 2.0, &mut opts) };
  assert_eq!(got, 0);
  // No exception went out: there was no env to throw from.
  assert!(lock_state().thrown.is_none());
}

#[test]
fn the_descriptors_carry_the_fast_entry_of_the_signatures() {
  let _serial = serial();
  install();
  // A signature the fast call takes carries the entry; one of the host does
  // not.
  assert!(!api::__WEB0_FN_FAST_H.fast_entry.is_null());
  assert!(!api::__WEB0_FN_FAST_ASSERT.fast_entry.is_null());
  assert!(api::__WEB0_FN_GREET.fast_entry.is_null());
  // A function without arguments has the receiver and the options alone, and
  // stays on the slow path.
  assert!(api::__WEB0_FN_FAIL.fast_entry.is_null());
}

#[test]
fn each_abi_value_maps_back_to_itself() {
  use web0_plugin::{Mode, Nav, ShowState, Trust, WindowEventKind};

  for abi in [raw::TRUST_APP, raw::TRUST_WEB] {
    assert_eq!(Trust::of(abi).expect("the trust of the ABI").abi(), abi);
  }
  for abi in [raw::NAV_EXTERNAL, raw::NAV_DENY, raw::NAV_ALLOW] {
    assert_eq!(Nav::of(abi).expect("the nav of the ABI").abi(), abi);
  }
  for abi in [
    raw::MODE_NORMAL,
    raw::MODE_FRAMELESS,
    raw::MODE_TRANSPARENT,
    raw::MODE_TOOL,
    raw::MODE_PET,
    raw::MODE_FULLSCREEN,
  ] {
    assert_eq!(Mode::of(abi).expect("the mode of the ABI").abi(), abi);
  }
  for abi in [
    raw::SHOW_NORMAL,
    raw::SHOW_MINIMIZED,
    raw::SHOW_MAXIMIZED,
    raw::SHOW_FULLSCREEN,
  ] {
    assert_eq!(ShowState::of(abi).expect("the show of the ABI").abi(), abi);
  }
  for abi in [
    raw::EVENT_MOVED,
    raw::EVENT_RESIZED,
    raw::EVENT_FOCUSED,
    raw::EVENT_BLURRED,
    raw::EVENT_CLOSED,
    raw::EVENT_SHOWN,
    raw::EVENT_HIDDEN,
    raw::EVENT_READY,
    raw::EVENT_CLOSE,
    raw::EVENT_TITLE,
    raw::EVENT_UNRESPONSIVE,
  ] {
    assert_eq!(
      WindowEventKind::of(abi)
        .expect("the event of the ABI")
        .abi(),
      abi
    );
  }
  assert!(Trust::of(-1).is_none());
  assert!(Nav::of(-1).is_none());
  assert!(Mode::of(-1).is_none());
  assert!(ShowState::of(-1).is_none());
  assert!(WindowEventKind::of(raw::EVENT_ALL as raw::EventKind).is_none());
}

#[test]
fn each_capability_bit_maps_back_to_itself() {
  use web0_plugin::WindowCapabilities;

  let bit_li = [
    raw::WINCAP_MULTI_WINDOW,
    raw::WINCAP_FRAMELESS,
    raw::WINCAP_TRANSPARENT,
    raw::WINCAP_ON_TOP,
    raw::WINCAP_SKIP_TASKBAR,
    raw::WINCAP_IGNORE_MOUSE,
    raw::WINCAP_FORWARD_MOUSE,
    raw::WINCAP_MOVE,
    raw::WINCAP_DRAG,
    raw::WINCAP_TRAY,
    raw::WINCAP_LIVE_SHAPE,
    raw::WINCAP_SHOW_HIDE,
  ];
  let all = bit_li.iter().fold(0, |bits, bit| bits | bit);
  assert_eq!(WindowCapabilities::of(all).bits(), all);
  for bit in bit_li {
    assert_eq!(WindowCapabilities::of(bit).bits(), bit);
  }
  assert_eq!(WindowCapabilities::default().bits(), 0);
}

#[test]
fn the_status_map_names_one_error_of_each_kind() {
  use web0_plugin::{HostError, JsError};

  for (status, text) in [
    (raw::ERR_NOT_ALLOWED, "the call was refused"),
    (raw::ERR_NO_WINDOW, "there is no such window"),
    (raw::ERR_UNSUPPORTED, "the platform cannot do that"),
    (raw::ERR_STATE, "the call is not possible now"),
    (raw::ERR_CLOSED, "the resource is closed"),
    (
      raw::ERR_ABI,
      "the plugin and this client do not share an ABI",
    ),
    (
      raw::ERR_ARG,
      "the plugin was given an argument it does not take",
    ),
  ] {
    let error = HostError::of(status, 0, String::new()).expect_err("the status names a refusal");
    assert_eq!(error.to_string(), text);
    assert_eq!(JsError::from(error).message(), text);
  }
  // The text and the code of the host win, and OK names no error.
  let error = HostError::of(raw::ERR_ARG, 7, "the host says".into()).expect_err("a refusal");
  assert_eq!(error.to_string(), "the host says");
  let js = JsError::from(error);
  assert_eq!(js.message(), "the host says");
  assert_eq!(js.code(), Some(7));
  assert!(HostError::of(raw::OK, 0, String::new()).is_ok());
  let unknown = HostError::of(-1, 0, String::new()).expect_err("an unknown status");
  assert_eq!(unknown.to_string(), "the host answered status -1: ");
}
