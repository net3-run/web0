// A fast entry calls no host, and an argument of Env is the table of it.
#[web0_plugin::export(fast)]
fn who(env: &web0_plugin::Env<'_>) -> u32 {
  0
}

fn main() {}
