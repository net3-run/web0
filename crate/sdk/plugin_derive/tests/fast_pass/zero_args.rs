// A function without arguments carries the receiver and the options of the
// call alone, which the fast call takes.
#[web0_plugin::export(fast)]
fn tick() -> u32 {
  0
}

fn main() {}
