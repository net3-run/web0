// A fast entry answers void, a 32 bit integer or a double: a string is an
// owned value the host makes.
#[web0_plugin::export(fast)]
fn name(a: u32) -> &'static str {
  ""
}

fn main() {}
