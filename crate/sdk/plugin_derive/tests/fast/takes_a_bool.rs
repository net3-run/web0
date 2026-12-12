// A boolean crosses a fast call as the truth of any value, where the slow
// path takes a boolean alone.
#[web0_plugin::export(fast)]
fn flip(on: bool) -> u32 {
  0
}

fn main() {}
