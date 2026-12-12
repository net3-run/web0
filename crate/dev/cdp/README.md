[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_cdp

DevTools 协议的客户端：连上本机任何一个 Chromium 的远程调试端点，发命令、收事件、截图。

不依赖插件 SDK，也不依赖引擎，对着系统里装的 Chrome 就能开发与测试页面脚本。一个连接一条线程，阻塞读写，没有异步运行时：调试端点只在回环上，一次往返是微秒级。

随包带一个二进制 `web0-cdp`，给脚本化测试最常用的两条命令，求值与截图。

- [连接](#连接)
- [发命令与收事件](#发命令与收事件)
- [常用命令](#常用命令)
- [分帧](#分帧)
- [命令行](#命令行)
- [错误](#错误)

## 连接

调试端点有两种。

Chrome 带 `--remote-debugging-port=<端口>` 起时，`http://127.0.0.1:<端口>` 就是浏览器级端点，客户端从 `/json/version` 取 WebSocket 的地址。

Chrome 带 `--remote-debugging-pipe` 起时，调试器在文件描述符 3 上读、在 4 上写，一条消息是一段以 NUL 结尾的 JSON。管道留在这一头的两端交给出 `Endpoint::Pipe`：`write` 是调试器读的那一端，`read` 是调试器写的那一端。

```rust
use web0_cdp::conn::{Client, Endpoint};

// 连上调试端口
let client = Client::open(Endpoint::Http("http://127.0.0.1:9222".into()))?;

// 或者连上管道，只在 unix 上有
let client = Client::open(Endpoint::Pipe { write, read })?;
```

## 发命令与收事件

`send` 写出一条命令，等到对应 id 的回包才返回。目标给 `None` 时发到浏览器级，给一个 `Target` 时带着它的会话。等的路上到达的事件不丢，留在客户端里。

```rust
use std::time::Duration;

use sonic_rs::json;

// 列出调试器的全部目标
let target_li = client.send(None, "Target.getTargets", json!({}))?;

// 取走已经到达的事件，其余的留着
let event_li = client.event_li("Page.loadEventFired");

// 取下一条事件，没有就等，等到超时；只在 unix 上有
let event = client.event_wait(Some(&page), "Page.loadEventFired", Duration::from_secs(10))?;
```

`event_wait` 靠 poll 等管道或套接字可读，所以只在 unix 上有。

读写都是阻塞的，没有超时：一条命令要等到回包，页面里的求值不返回就一直等。只有 `event_wait` 带时限，脚本里给整个进程设时限更稳妥。

## 常用命令

协议类型不生成：命令名是字符串，参数用 `sonic_rs::Value` 组。常用的几条有薄封装，都是 `Client` 的方法。

- `attach`：贴到一个目标上，之后发给它的命令都带着这个会话。
- `target_li`：列出调试器的全部目标。
- `page`：第一个页面，一个页面都没有时新建一个空白页。
- `page_new`：在一个网址上新建页面。
- `navigate`：在目标里开始一次导航。
- `evaluate`：在目标里求值，结果按值带回；页面里抛了异常时是 `Error::Throw`。
- `screenshot`：目标当前的画面，PNG 的字节。
- `click`、`mouse`、`key`、`viewport`：鼠标与键盘的输入，以及视口的仿真。

完整的使用演示在 `examples/eval.rs`：

```rust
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
```

## 分帧

`socket` 是 WebSocket 客户端的半边，按 RFC 6455：握手、客户端掩码、分片、ping 与 pong、关闭帧。不带 TLS，因为调试端点只在本机。给任何实现了 `Read` 加 `Write` 的流用：

```rust
use web0_cdp::socket::{self, Msg};

// 握手，校验服务端算出来的摘要
socket::handshake(&mut stream, "127.0.0.1:9222", "/devtools/page/1")?;

// 发一帧文本，收一帧
socket::send(&mut stream, socket::OP_TEXT, b"hello")?;
if let Msg::Text(text) = socket::recv(&mut stream)? {
  println!("{text}");
}
```

## 命令行

二进制 `web0-cdp` 只管命令行与打印：

```
cargo install --path crate/dev/cdp
```

`eval` 把表达式的结果以 JSON 打到标准输出，`screenshot` 把页面存成 PNG：

```
web0-cdp --port 9222 eval 'document.title'
web0-cdp --port 9222 screenshot out.png
```

- `--port <n>`、`-p <n>`、`--port=<n>`：调试端口，必填，三种写法等价。
- `--help`、`-h`：用法。

退出码：

- `0`：成功。
- `2`：用法错。
- `3`：端口上没有应答。
- `4`：页面里抛了异常。
- `1`：其它错误。

## 错误

`Error` 在 `error.rs`，库的错误经 `thiserror` 透明转发。`Refused` 是调试器拒了命令，`Throw` 是页面里抛了异常，`Closed` 是连接断了，`Timeout` 是等事件超时。`code` 给出命令行的退出码。

