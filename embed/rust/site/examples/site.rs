//! A site out of a directory, and what a few of its paths come to.
//!
//! Run with `cargo run -p web0_site --example site`.

use std::path::Path;

use web0_site::{Answer, Site};

fn main() {
  // The directory of the examples is the site, for the demonstration.
  let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("examples");
  let site = Site::new(&root).expect("the examples are a site");

  for path in ["/", "/site.rs", "/../Cargo.toml", "/nope.txt"] {
    match site.read(path) {
      Answer::File {
        mime,
        charset,
        bytes,
      } => println!("{path}: {mime} {charset:?}, {} bytes", bytes.len()),
      Answer::Dir => println!("{path}: a directory, ask again with a slash"),
      Answer::Missing { why, denied } => println!("{path}: {why}, refused {denied}"),
    }
  }
}
