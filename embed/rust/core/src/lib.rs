//! The embedding core of web0: the three engines the C++ of the layer calls.
//!
//! The crate holds the capability vocabulary ([`Cap`], [`CapSet`]), the
//! policy engine ([`Policy`]), and the site engine ([`Site`]). Each one keeps
//! the shape its header names in `embed/include/`, and the C interface lives
//! in [`ffi`].
//!
//! ```
//! use web0_core::{Cap, CapSet};
//!
//! let set = CapSet::parse(&["win:read"])?;
//! assert!(set.has(Cap::WinRead));
//! # Ok::<(), web0_core::UnknownName<'_>>(())
//! ```

mod cap;
mod error;
pub mod ffi;
mod mime;
mod origin;
mod policy;
mod site;

pub use cap::{Cap, CapSet};
pub use error::{PolicyError, SiteError, UnknownName, Why};
pub use origin::Origin;
pub use policy::{Ask, Policy, Rule};
pub use site::{Answer, Range, Site};
