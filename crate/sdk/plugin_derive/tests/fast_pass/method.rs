// A method of a resource with scalar arguments takes the fast call: the host
// lends the receiver, and the entry answers the scalar.
#[web0_plugin::resource]
struct Counter {
  n: u32,
}

#[web0_plugin::export(fast)]
impl Counter {
  #[web0_plugin::export]
  fn count(&self) -> u32 {
    self.n
  }

  #[web0_plugin::export]
  fn add(&mut self, by: u32) -> u32 {
    self.n += by;
    self.n
  }
}

fn main() {}
