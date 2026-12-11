//! The example plugin of the SDK (0309): the fixture of the V8 host test
//! (0310). It touches every shape a plugin has: a synchronous function, a
//! tuple, a struct of the page, an error, a panic, an `async fn`, the buffers
//! of the host and a resource with methods.

use web0_plugin::plugin;

/// The module a page imports as `web0:demo`.
#[plugin(name = "demo")]
mod api {
  use std::time::Duration;

  use web0_plugin::{
    Env, JsError, MutBuf, Own, OwnedBuf, Take, export, spawn_blocking,
  };

  /// Adds two numbers.
  #[export]
  pub fn add(a: u32, b: u32) -> u32 {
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
      std::thread::sleep(Duration::from_millis(u64::from(ms)));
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
}
