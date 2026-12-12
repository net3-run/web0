// The host converts f64 alone: a signature of f32 says so where it is read.
#[web0_plugin::export]
fn narrow(v: f32) -> u32 {
  v as u32
}

fn main() {}
