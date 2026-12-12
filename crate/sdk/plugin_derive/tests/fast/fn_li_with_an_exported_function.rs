// A plugin with fn_li registers the functions the list names: an #[export]
// of its own module would be a function of no registration.
mod math {
  #[web0_plugin::export]
  pub fn add(a: u32, b: u32) -> u32 {
    a + b
  }
}

#[web0_plugin::plugin(name = "mixed", fn_li = [math::add])]
mod api {
  #[web0_plugin::export]
  pub fn extra(a: u32) -> u32 {
    a
  }
}

fn main() {}
