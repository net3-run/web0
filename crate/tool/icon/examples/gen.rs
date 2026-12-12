//! Writes the icon sets and the product images of the five platforms for a
//! logo, into a directory.
//!
//! ```sh
//! cargo run -p web0_icon --example gen -- asset/logo.svg dist/icons
//! ```

use std::{env, fs, path::Path, process};

use web0_icon::{
  Logo, Look, Result, platform,
  product::{self, Art},
};

fn main() -> Result<()> {
  let mut arg_li = env::args().skip(1);
  let (svg_path, out_dir) = match (arg_li.next(), arg_li.next()) {
    (Some(svg_path), Some(out_dir)) => (svg_path, out_dir),
    _ => {
      eprintln!("usage: gen <logo.svg> <out dir>");
      process::exit(2)
    }
  };
  let text = fs::read_to_string(&svg_path)?;
  let logo = Logo::parse(&text)?;
  let look = Look::new([0.0, 0.0, 1.0, 1.0], 0.06, "", 0.22)?;
  let root = Path::new(&out_dir);
  platform::mac(root.join("mac"), &logo, look)?;
  platform::win(root.join("win"), &logo, look)?;
  platform::linux(root.join("linux"), &logo, look, &text)?;
  platform::android(root.join("android"), &logo, look)?;
  platform::ios(root.join("ios/AppIcon.appiconset"), &logo, look)?;
  let art = Art::Logo(&logo);
  product::tray(root.join("tray"), &logo, look)?;
  product::phone(root.join("splash"), art, look, product::Fit::Cover, None)?;
  product::installer(root.join("installer"), art, art, look)?;
  println!("icons in {}", root.display());
  Ok(())
}
