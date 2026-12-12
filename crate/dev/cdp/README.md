[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_cdp

DevTools 协议的客户端：连上本机任何一个 Chromium 的远程调试端点，发命令、收事件、截图。

不依赖插件 SDK，也不依赖引擎，对着系统里装的 Chrome 就能开发与测试页面脚本。一个连接一条线程，阻塞读写，没有异步运行时：调试端点只在回环上，一次往返是微秒级。

随包带一个二进制 `web0-cdp`：`eval` 求值、`screenshot` 截图，`run` 按脚本把页面走一遍并留下图与报告。

- [连接](#连接)
- [发命令与收事件](#发命令与收事件)
- [常用命令](#常用命令)
- [视觉脚本](#视觉脚本)
- [库](#库)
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

// 取下一条事件，没有就等，等到超时
let event = client.event_wait(Some(&page), "Page.loadEventFired", Duration::from_secs(10))?;
```

`event_wait` 等管道或套接字可读，等到时限：unix 上靠 poll，其他地方靠套接字的读超时。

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
- `insert_text`：向有焦点的元素插入文本，输入事件照常送出。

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
  client.event_wait(Some(&page), "Page.loadEventFired", Duration::from_secs(10))?;
  let title = client.evaluate(&page, "document.title")?;
  println!("{}", sonic_rs::to_string(&title)?);

  // 截图
  let png = client.screenshot(&page)?;
  println!("{} bytes of PNG", png.len());

  client.close()
}
```

## 视觉脚本

脚本是 NestedText：页面、尺寸与一串步骤，一项一步。

```text
open: index.html
size: 1280x800
dpr: 2
threshold: 0.5
step_li:
  - wait: .row
  - wait_ms: 300
  - shot: page.png
    golden: golden/page.png
  - eval: document.title
    expect: sysinfo
  - click: .sort
  - type: "#filter"
    text: chrome
```

- `open`：站点根下的页面。
- `size`、`dpr`：视口与设备缩放，同一脚本在任何宿主上出同一尺寸的图。
- `threshold`：与基准图相比允许的差异百分比，默认 0.5；`threshold_macos`、`threshold_linux`、`threshold_win` 按平台覆盖。
- `wait`：等元素出现，页面里的 MutationObserver 在出现时立即返回，15 秒超时。
- `wait_ms`：等固定时间。
- `shot`：截图；带 `golden` 时与脚本目录下的基准图逐像素比较，不同的像素标红，写到输出目录的同名 `.diff.png`。
- `eval`：在页面里求值，`expect` 按类型比较，布尔、数字、字符串各算各的。
- `click`：点元素中心；`type`：聚焦元素并输入 `text`。
- 值两头的引号会去掉，选择器里带空格也照写。

`run` 的启动路径：

```sh
# 系统 Chrome，ui_dir 经回环 HTTP 服务，不需要客户端
web0-cdp run test/main.nt --chrome --out out

# 客户端离屏跑，页面经 app:// 加载
web0-cdp run test/main.nt --app <bundle|dir> [--entry main.js] --out out
```

`--chrome` 的应用目录从脚本所在目录往上找，第一个带 `web0.nt` 的就是它；页面根是其中的 `ui_dir`，默认 `ui`。

`--app` 的 bundle 入口是 `Contents/Resources/app/main.js`，目录入口是 `main.js`；没有时在应用目录里按 `web0.nt` 写一个临时启动脚本，退出时删除。目录不可写就要求 `--entry`。跑完、出错与 Ctrl-C 都会杀掉整个进程组。

输出：

- `out/report.md`：每步一行，结果、耗时、差异比例；失败停在第一步，报告写明是哪一步。
- `out/*.png`：`shot` 的图与差异图。
- 标准输出只有一行结论与报告路径。

## 库

`spec` 解析脚本，`launch` 起浏览器并管好进程组，`server` 是给 Chrome 的静态服务，`compare` 比对两张图；`run` 就是它们加 `conn` 与 `cmd`。

`launch` 从浏览器的标准错误里读到 `DevTools listening on ws://…` 才拿到端点，再等 `Target.targetCreated` 报出第一个页面：不读端口文件，也不轮询 `/json/list`。

```rust
use std::path::Path;

use web0_cdp::{
  conn::{Client, Endpoint},
  launch::Launch,
  spec::Spec,
};

let spec = Spec::read(Path::new("test/main.nt"))?;
let launch = Launch::chrome()?;
let mut client = Client::open(Endpoint::Http(launch.base().into()))?;
let page = client.page()?;
client.viewport(&page, spec.size.width, spec.size.height, spec.dpr)?;
client.navigate(&page, "http://127.0.0.1:<端口>/index.html")?;
// 步骤由调用方走：求值、点击、输入、截图
client.close()?;
launch.close();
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

`eval` 把表达式的结果以 JSON 打到标准输出，`screenshot` 把页面存成 PNG，`run` 走脚本：

```
web0-cdp --port 9222 eval 'document.title'
web0-cdp --port 9222 screenshot out.png
web0-cdp run test/main.nt --chrome --out out
```

- `--port <n>`、`-p <n>`、`--port=<n>`：调试端口，`eval` 与 `screenshot` 必填，三种写法等价。
- `--chrome`：起系统 Chrome，`ui_dir` 经回环 HTTP 服务。
- `--app <bundle|dir>`：起客户端，离屏加载页面；与 `--chrome` 只能给一个。
- `--entry <file>`：`--app` 的启动脚本，覆盖约定位置。
- `--out <dir>`：报告与图的目录，默认 `out`。
- `--help`、`-h`：用法。

退出码：

- `0`：成功。
- `2`：用法错，或脚本读不出来。
- `3`：端口上没有应答，或浏览器没有起来。
- `4`：脚本里有失败的步骤，或页面里抛了异常。
- `1`：其它错误。

## 错误

`Error` 在 `error.rs`，库的错误经 `thiserror` 透明转发。`Spec` 是脚本写错，`Refused` 是调试器拒了命令，`Throw` 是页面里抛了异常，`Closed` 是连接断了，`Timeout` 是等事件超时，`Png` 是图读不出来。`code` 给出命令行的退出码。

