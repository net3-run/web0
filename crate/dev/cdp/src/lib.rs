//! The DevTools protocol client of web0: commands and events to any Chromium
//! over the loopback, in one thread and without an async runtime. A
//! connection is a thread; [`conn::Client::send`] writes a command and returns
//! with its reply, and the events on the way stay with the client. The
//! commands a script of visual tests needs are methods of the client as well,
//! in [`cmd`].
//!
//! ```no_run
//! use web0_cdp::conn::{Client, Endpoint};
//!
//! # fn main() -> web0_cdp::Result<()> {
//! let mut client = Client::open(Endpoint::Http("http://127.0.0.1:9222".into()))?;
//! let page = client.page()?;
//! let two = client.evaluate(&page, "1 + 1")?;
//! assert_eq!(two, sonic_rs::json!(2));
//! client.close()?;
//! # Ok(())
//! # }
//! ```

pub mod cmd;
pub mod conn;
pub mod error;
pub mod socket;

pub use error::{Error, Result};
