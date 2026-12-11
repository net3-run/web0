//! __NAME__: a plugin of web0.

use web0_plugin::plugin;

/// The module a page imports as `web0:__NAME__`.
#[plugin(name = "__NAME__")]
mod api {
  use web0_plugin::export;

  /// Adds two numbers.
  #[export]
  pub fn add(a: u32, b: u32) -> u32 {
    a + b
  }

  /// A point of the plane, crossed as `{ x, y }`.
  #[derive(web0_plugin::FromJs, web0_plugin::ToJs)]
  pub struct Point {
    pub x: f64,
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
}
