// An optional argument crosses as the slot of the host, which a fast entry
// cannot take.
#[web0_plugin::export(fast)]
fn maybe(a: Option<u32>) -> u32 {
  a.unwrap_or(0)
}

fn main() {}
