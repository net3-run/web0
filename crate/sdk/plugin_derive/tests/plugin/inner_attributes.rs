// The inner attributes of the module stay in it, before its items.
#[web0_plugin::plugin(name = "inner")]
mod api {
  #![allow(dead_code)]

  #[web0_plugin::export]
  pub fn add(a: u32, b: u32) -> u32 {
    a + b
  }
}

fn main() {}
