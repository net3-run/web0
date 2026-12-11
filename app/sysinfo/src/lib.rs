//! The sysinfo plugin of the reference app of web0: what the host measures
//! and what the page reads. The readings and the arithmetic on them are in
//! `sampler`; `bind` carries them across the boundary of the plugin SDK.

pub mod bind;
pub mod error;
pub mod sampler;

pub use error::{Error, Result};
