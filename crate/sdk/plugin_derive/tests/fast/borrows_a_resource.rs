// A borrow of a resource goes through the host of the call, which a fast
// entry cannot reach.
struct Meter;

#[web0_plugin::export(fast)]
fn read(meter: &Meter) -> u32 {
  0
}

fn main() {}
