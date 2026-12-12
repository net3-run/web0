// A method takes no text on the fast call: the host lends the receiver, and
// the bytes of a string are no part of it.
#[web0_plugin::resource]
struct Counter;

#[web0_plugin::export]
impl Counter {
  #[web0_plugin::export(fast)]
  fn len(&self, text: &str) -> u32 {
    text.len() as u32
  }
}

fn main() {}
