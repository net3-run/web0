//! The example plugin of the SDK (0309): the fixture of the V8 host test
//! (0310). It touches every shape a plugin has: a synchronous function, a
//! tuple, a struct of the page, an error, a panic, an `async fn`, the buffers
//! of the host, a resource with methods, a channel of the page, and the fast
//! entries of 0307 with the counters the host test reads.

use web0_plugin::plugin;

/// The module a page imports as `web0:demo`.
#[plugin(name = "demo")]
mod api {
  use std::{
    sync::{
      Mutex,
      atomic::{AtomicU64, Ordering},
    },
    thread::{current, sleep},
    time::Duration,
  };

  use web0_plugin::{
    Env, JsChannel, JsError, JsFunction, MutBuf, Own, OwnedBuf, Take, entry, export, spawn_blocking,
  };

  // The counters the V8 host test reads (0310). The body of an entry bumps
  // them whichever way V8 reached it, so a count says that the call reached
  // the plugin, and `mark_entry` says on which thread.
  static HEAT_CALLS: AtomicU64 = AtomicU64::new(0);
  static SLOW_CALLS: AtomicU64 = AtomicU64::new(0);
  static FAIL_CALLS: AtomicU64 = AtomicU64::new(0);
  static COUNTER_DROPS: AtomicU64 = AtomicU64::new(0);
  static CHANNEL_DROPS: AtomicU64 = AtomicU64::new(0);
  // The thread the page marked, and the thread of the entry under way, as
  // words of the ids: the FNV-1a of the text of one id stands for that id
  // alone within the process.
  static MARKED_THREAD: AtomicU64 = AtomicU64::new(0);
  static LAST_ENTRY_THREAD: AtomicU64 = AtomicU64::new(0);

  thread_local! {
    // The word of the id of this thread: the id is one for the life of the
    // thread, so the FNV of its text is hashed once, not at every entry.
    static THREAD_WORD: u64 = {
      const FNV_OFFSET: u64 = 0xcbf2_9ce4_8422_2325;
      const FNV_PRIME: u64 = 0x0000_0100_0000_01b3;
      let text = format!("{:?}", current().id());
      let mut word = FNV_OFFSET;
      for byte in text.as_bytes() {
        word ^= u64::from(*byte);
        word = word.wrapping_mul(FNV_PRIME);
      }
      word
    };
  }

  fn thread_word() -> u64 {
    THREAD_WORD.with(|word| *word)
  }

  fn mark_entry() {
    LAST_ENTRY_THREAD.store(thread_word(), Ordering::Relaxed);
  }

  /// Answers how many calls reached `heat`, on either entry (0310).
  #[export]
  pub fn fast_calls() -> u64 {
    HEAT_CALLS.load(Ordering::Relaxed)
  }

  /// Answers how many calls reached `heat_slow`, the forced slow one (0310).
  #[export]
  pub fn slow_calls() -> u64 {
    SLOW_CALLS.load(Ordering::Relaxed)
  }

  /// Answers how many calls reached `fail_at` (0310).
  #[export]
  pub fn fail_calls() -> u64 {
    FAIL_CALLS.load(Ordering::Relaxed)
  }

  /// Answers how many counters the plugin let go of (0310).
  #[export]
  pub fn counter_drops() -> u64 {
    COUNTER_DROPS.load(Ordering::Relaxed)
  }

  /// Answers how many channels the plugin let go of (0310).
  #[export]
  pub fn channel_drops() -> u64 {
    CHANNEL_DROPS.load(Ordering::Relaxed)
  }

  /// Answers whether the entry under way last ran on the marked thread (0310).
  #[export]
  pub fn last_thread_matches() -> bool {
    let marked = MARKED_THREAD.load(Ordering::Relaxed);
    marked != 0 && marked == LAST_ENTRY_THREAD.load(Ordering::Relaxed)
  }

  /// Answers how many calls reached a fast entry (0310). The counter lives in
  /// `fast_run`, so a call of the same body on the slow entry does not grow it.
  #[export]
  pub fn fast_entries() -> u64 {
    entry::fast_entries()
  }

  /// Zeros the counters of the calls; the drops and the thread stay (0310).
  #[export]
  pub fn reset_calls() {
    HEAT_CALLS.store(0, Ordering::Relaxed);
    SLOW_CALLS.store(0, Ordering::Relaxed);
    FAIL_CALLS.store(0, Ordering::Relaxed);
    entry::fast_entries_reset();
  }

  /// Records the thread of the caller (0310).
  #[export]
  pub fn mark_thread() {
    MARKED_THREAD.store(thread_word(), Ordering::Relaxed);
  }

  /// Adds two numbers.
  #[export]
  pub fn add(a: u32, b: u32) -> u32 {
    mark_entry();
    a + b
  }

  /// Swaps the halves of a pair.
  #[export]
  pub fn swap(pair: (u32, u32)) -> (u32, u32) {
    (pair.1, pair.0)
  }

  /// A point of the plane, crossed as `{ x, y }`.
  #[derive(web0_plugin::FromJs, web0_plugin::ToJs)]
  pub struct Point {
    /// The x of the point.
    pub x: f64,
    /// The y of the point.
    pub y: f64,
  }

  /// The middle of two points.
  #[export]
  pub fn midpoint(a: Point, b: Point) -> Point {
    Point {
      x: (a.x + b.x) / 2.0,
      y: (a.y + b.y) / 2.0,
    }
  }

  /// Fails with an error of the page.
  #[export]
  pub fn fail() -> Result<u32, JsError> {
    Err(JsError::error("the example fails"))
  }

  /// Panics: an unwind build turns it into an `Error` of the page.
  #[export]
  pub fn boom() -> u32 {
    panic!("the example panics")
  }

  /// Resolves with `ms` after that many milliseconds.
  #[export]
  pub async fn later(ms: u32) -> Result<u32, JsError> {
    spawn_blocking(move || {
      sleep(Duration::from_millis(u64::from(ms)));
      ms
    })
    .await
  }

  /// Writes one value through the bytes of the page.
  #[export]
  pub fn fill(mut bytes: MutBuf<'_>, value: u32) -> u32 {
    bytes.fill(value as u8);
    bytes.len() as u32
  }

  /// Fills new bytes the host allocates in the sandbox.
  #[export]
  pub fn make_buf(env: &Env<'_>, len: u32) -> Result<OwnedBuf, JsError> {
    let mut bytes = OwnedBuf::new(env, len as usize)?;
    bytes.as_mut_slice().fill(7);
    Ok(bytes)
  }

  /// A counter the page holds: an opaque resource.
  #[web0_plugin::resource]
  pub struct Counter {
    n: u32,
  }

  impl Counter {
    fn new(n: u32) -> Self {
      Self { n }
    }
  }

  /// The methods of the counter, on the prototype of the wrapper.
  #[export]
  impl Counter {
    /// Reads the count.
    #[export]
    pub fn count(&self) -> u32 {
      self.n
    }

    /// Adds to the count and answers it.
    #[export]
    pub fn bump(&mut self, n: u32) -> u32 {
      mark_entry();
      self.n += n;
      self.n
    }
  }

  /// Makes a counter.
  #[export]
  pub fn make() -> Own<Counter> {
    Own::new(Counter::new(0))
  }

  /// Reads a counter without taking it.
  #[export]
  pub fn count(counter: &Counter) -> u32 {
    counter.n
  }

  /// Adds to a counter in place.
  #[export]
  pub fn bump(counter: &mut Counter, n: u32) -> u32 {
    counter.n += n;
    counter.n
  }

  /// Takes the counter back, which closes the wrapper at once.
  #[export]
  pub fn close(counter: Take<Counter>) -> u32 {
    counter.n
  }

  /// Adds on the fast path of 0307: the entry the V8 host test calls where
  /// TurboFan optimized the call site (0310). The signature stays one the
  /// fast path takes; the counter counts the calls on either entry.
  #[export]
  pub fn heat(a: u32, b: u32) -> u32 {
    HEAT_CALLS.fetch_add(1, Ordering::Relaxed);
    mark_entry();
    a.wrapping_add(b)
  }

  /// Answers the 64 bit value as it came: a BigInt past the safe range, on
  /// the slow entry alone (0310).
  #[export]
  pub fn heat2(a: u64) -> u64 {
    a
  }

  /// Answers the length of the text in UTF-8 bytes, on the fast entry where
  /// the call site is optimized (0310).
  #[export]
  pub fn text_len(text: &str) -> u32 {
    text.len() as u32
  }

  /// Answers a 32 bit number as it came: the fast entry ranges the double of
  /// the call site as the slow entry ranges the number (0310).
  #[export]
  pub fn echo_u32(a: u32) -> u32 {
    a
  }

  /// A slow call by construction: the answer is a `String`, which no fast
  /// entry carries back, so every call takes the slow one (0310).
  #[export]
  pub fn heat_slow(a: u32) -> String {
    SLOW_CALLS.fetch_add(1, Ordering::Relaxed);
    mark_entry();
    a.to_string()
  }

  /// Fails after a counted side effect: an optimized call takes the fast
  /// entry of 0307, which throws without a second call of the body, so the
  /// count of one call is one (0310).
  #[export]
  pub fn fail_at(n: u32) -> Result<u32, JsError> {
    FAIL_CALLS.fetch_add(1, Ordering::Relaxed);
    mark_entry();
    Err(JsError::error(format!("the example fails at {n}")))
  }

  /// Lets a counter go, counted for the finalizer assertions of the test
  /// (0310). The host drops the box of the value on the thread of its
  /// context, and this drop runs with it.
  impl Drop for Counter {
    fn drop(&mut self) {
      COUNTER_DROPS.fetch_add(1, Ordering::Relaxed);
    }
  }

  /// The channel of the page the plugin keeps across threads (0310).
  static CHANNEL: Mutex<Option<JsChannel>> = Mutex::new(None);

  /// Keeps the function of the page the plugin calls back, and answers the id
  /// of the channel (0310). One channel at a time: another `listen` replaces
  /// the one before it.
  #[export]
  pub fn listen(env: &Env<'_>, done: JsFunction<'_>) -> Result<u64, JsError> {
    mark_entry();
    let channel = env.channel(&done)?;
    let id = channel.id();
    *CHANNEL.lock().expect("the channel lock") = Some(channel);
    Ok(id)
  }

  /// Calls `f` of the page while `counter` stays borrowed for mutation
  /// (0310): the call may reenter the plugin, and the second borrow of the
  /// same value refuses with `resource is borrowed`.
  #[export]
  pub fn reenter(env: &Env<'_>, counter: &mut Counter, f: JsFunction<'_>) -> Result<u32, JsError> {
    counter.n += 1;
    let answer: u32 = env.call(&f, None, ())?;
    Ok(counter.n + answer)
  }

  /// Lets the channel go, and answers how many went before it (0310).
  #[export]
  pub fn forget_channel() -> u64 {
    if let Some(channel) = CHANNEL.lock().expect("the channel lock").take() {
      drop(channel);
      CHANNEL_DROPS.fetch_add(1, Ordering::Relaxed);
    }
    CHANNEL_DROPS.load(Ordering::Relaxed)
  }

  /// Calls the page over the channel from another thread, and answers one
  /// more than the page did (0310).
  #[export]
  pub async fn ping(n: u32) -> Result<u32, JsError> {
    let channel = CHANNEL
      .lock()
      .expect("the channel lock")
      .as_ref()
      .ok_or_else(|| JsError::error("nothing listens"))?
      .clone();
    let answer: u32 = channel.call_async((n,)).await?;
    Ok(answer + 1)
  }

  /// Posts one call of the page over the channel, and waits for nothing
  /// (0310).
  #[export]
  pub fn emit_now(n: u32) -> Result<(), JsError> {
    let channel = CHANNEL
      .lock()
      .expect("the channel lock")
      .as_ref()
      .ok_or_else(|| JsError::error("nothing listens"))?
      .clone();
    channel.emit((n,))
  }
}
