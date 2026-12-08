//! Icons and product images of a web0 app, out of one SVG: the five
//! platforms' icon sets, the splash, the tray icon and the installer art.
//!
//! The example is compiled and never run: it writes into the directory it
//! names.
//!
//! ```no_run
//! use std::fs;
//!
//! use web0_icon::{Logo, Look, platform};
//!
//! # fn main() -> web0_icon::Result<()> {
//! let svg = fs::read_to_string("logo.svg")?;
//! let logo = Logo::parse(&svg)?;
//! let look = Look::new([0.0, 0.0, 1.0, 1.0], 0.06, "1a73e8", 0.22)?;
//! platform::mac("dist/mac", &logo, look)?;
//! platform::win("dist/win", &logo, look)?;
//! platform::linux("dist/linux", &logo, look, &svg)?;
//! # Ok(())
//! # }
//! ```

mod cache;
mod codec;
pub mod error;
pub mod platform;
pub mod product;
pub mod svg;

pub use error::{Error, Result};
pub use svg::{Logo, Look};
