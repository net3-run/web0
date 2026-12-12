// A JS value crosses as the slot of the host, which a fast entry cannot
// reach, and no fast entry answers with one.
#[web0_plugin::export(fast)]
fn take(value: web0_plugin::Value<'_>) -> u32 {
  0
}

fn main() {}
