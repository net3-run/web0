// A fast entry carries the receiver and the options of the call beside its
// arguments: a function without arguments stays on the slow path.
#[web0_plugin::export(fast)]
fn tick() -> u32 {
  0
}

fn main() {}
