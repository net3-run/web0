[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_site

应用目录当作一个站点：网址里的路径换成文件，检查它没有跑出目录，读出来，按扩展名给出类型。

规则只有这一份。客户端在 `//content` 一侧只留薄壳，C 接口在 `web0_site.h`，五个平台共用。

- [路径](#路径)
- [答复](#答复)
- [使用](#使用)
- [接口](#接口)

## 路径

一段一段地解，空段不算。

- 百分号编码先解开，解完必须是 UTF-8。
- 拒绝 `.` 与 `..`，以及含斜杠、反斜杠、空字符、控制字符和 `<>:"|?*` 的段。五个平台的规则一样，不留给文件系统去表现差异。
- 拼出来的路径交给文件系统解析，解析结果必须在应用的目录之内。目录里的符号链接指向里面照给，指向外面一律拒绝。根目录在打开时解析一次。
- 目录以斜杠结尾的给里面的 `index.html`，没有就是没有；不以斜杠结尾的目录回「去加斜杠」，文件路径后面多了斜杠的是没有。不列目录。

## 答复

三种：文件、目录、没有。

- 文件带类型与字节。类型按扩展名查表，未知的按 `application/octet-stream`；`text/*` 与 SVG 带 `charset=utf-8`，免得中文乱码。
- 目录只说明要去带斜杠的网址，去处的拼法留给调用方。
- 没有带一句原因，并说明是「不存在」还是「被拒绝」：前者是常态，后者是页面或站点写错了。

## 使用

```rust
use web0_site::{Answer, Site};

let site = Site::new("app")?;
match site.read("/data.json") {
  Answer::File { mime, bytes, .. } => println!("{mime} {}", bytes.len()),
  Answer::Dir => println!("a directory: ask for it again with a slash"),
  Answer::Missing { why, denied } => println!("{why} {denied}"),
}
```

完整示例在 `examples/site.rs`，`cargo run -p web0_site --example site` 会跑。

## 接口

- `Site::new`：打开一个目录。不是目录、不在，各是一种错误。
- `Site::read`：一个网址的路径换来的答复。读文件，放在可以阻塞的线程上，任何线程都能调。
- `Site::root`：它服务的目录，已解析过。
- `Answer`：文件、目录、没有三种。
- `Error`：目录为什么不能当站点。
- C 接口的文本跨度是 `Text`，与 `web0_cap`、`web0_policy` 各有一份同名的定义：`//web0` 下的 crate 不能互相引用，cargo 工作区也不接受没有 `Cargo.toml` 的共享目录，这是既定的重复。

