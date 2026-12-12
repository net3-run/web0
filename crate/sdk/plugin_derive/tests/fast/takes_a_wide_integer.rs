// A 64 bit integer has no fast entry: V8 cuts the value to its width, where
// the slow path keeps the BigInt and its range.
#[web0_plugin::export(fast)]
fn wide(v: i64) -> i64 {
  v
}

fn main() {}
