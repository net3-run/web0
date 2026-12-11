// A fast entry answers a scalar, a boolean or nothing: a String is a value
// the host marshals through a slot of the call.
#[web0_plugin::export(fast)]
fn greet(who: String) -> String {
  who
}

fn main() {}
