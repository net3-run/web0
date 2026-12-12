// A skipped function is not registered, so it has no fast entry to assert.
#[web0_plugin::export(skip, fast)]
fn hidden(a: u32) -> u32 {
  a
}

fn main() {}
