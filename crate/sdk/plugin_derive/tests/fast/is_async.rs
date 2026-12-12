// An async function answers a Promise, which no fast entry carries back.
#[web0_plugin::export(fast)]
async fn later(ms: u32) -> u32 {
  ms
}

fn main() {}
