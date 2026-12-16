// A method takes no borrow of a resource on the fast call: the host lends the
// receiver alone.
#[web0_plugin::resource]
struct Meter;

#[web0_plugin::export]
impl Meter {
  #[web0_plugin::export(fast)]
  fn read(&self, meter: &Meter) -> u32 {
    let _ = meter;
    0
  }
}

fn main() {}
