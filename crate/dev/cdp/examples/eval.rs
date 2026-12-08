//! Evaluates in the first page of a debugger on the loopback, navigates it,
//! waits for the load and takes a screenshot.
//!
//! A debugger is needed first, a headless Chrome for example:
//! `"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" --headless=new --remote-debugging-port=9222`

use std::time::Duration;

use sonic_rs::json;
use web0_cdp::{
  Result,
  conn::{Client, Endpoint},
};

fn main() -> Result<()> {
  // 连上调试端口，取第一个页面
  let mut client = Client::open(Endpoint::Http("http://127.0.0.1:9222".into()))?;
  let page = client.page()?;

  // 在页面里求值，结果按值带回
  let two = client.evaluate(&page, "1 + 1")?;
  println!("{}", sonic_rs::to_string(&two)?);
  assert_eq!(two, json!(2));

  // 开启 Page 域，它的事件才会送出来
  client.send(Some(&page), "Page.enable", json!({}))?;

  // 导航之后等加载完成
  client.navigate(&page, "data:text/html,<title>x</title>")?;
  #[cfg(unix)]
  client.event_wait(Some(&page), "Page.loadEventFired", Duration::from_secs(10))?;
  let title = client.evaluate(&page, "document.title")?;
  println!("{}", sonic_rs::to_string(&title)?);

  // 截图
  let png = client.screenshot(&page)?;
  println!("{} bytes of PNG", png.len());

  client.close()
}
