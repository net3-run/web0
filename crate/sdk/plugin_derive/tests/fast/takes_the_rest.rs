// The rest of the arguments crosses as a value of the host, which a fast
// entry cannot take.
#[web0_plugin::export(fast)]
fn take(a: u32, rest: web0_plugin::Rest<web0_plugin::Value<'_>>) -> u32 {
  a
}

fn main() {}
