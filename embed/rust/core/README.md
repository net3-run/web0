[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_core

web0 的嵌入层判定核心：能力词表、权限与模块策略、来源匹配、站点目录与 MIME 类型，全是纯 Rust，不依赖 Chromium 的类型。

客户端的 C++ 通过 `embed/include/web0_cap.h`、`web0_policy.h` 与 `web0_site.h` 调它。这一层不做窗口、不碰 V8，只回答：这个名字是不是能力，这个来源能不能用这个权限，这个路径能不能给出文件。

- [使用](#使用)
- [能力](#能力)
- [策略](#策略)
- [站点](#站点)
- [C 接口](#c-接口)

## 使用

```rust
use web0_core::{Answer, Ask, Cap, CapSet, Origin, Policy, Range, Rule, Site};

let caps = CapSet::parse(&["win:read", "win:write"]).unwrap();
assert!(caps.has(Cap::WinRead));

let rule_li = [Rule {
  origin: "https://*.example.com",
  allow_li: &["camera", "plugin:sysinfo"],
}];
let policy = Policy::new(&rule_li).unwrap();
let origin = Origin {
  scheme: "https",
  host: "app.example.com",
  port: None,
  opaque: false,
  fenced: false,
};
assert!(policy.allows(origin, Ask::Module("sysinfo")));
assert!(policy.trusted(origin));

let site = Site::new("app").unwrap();
assert!(matches!(
  site.read("/index.html", Range::default(), false),
  Answer::File { .. }
));
```

## 能力

`Cap` 是一张封闭的词表：读写自己的窗口、改形态、开窗、碰别的窗口、与主脚本互发消息、保活与退出。名字就是 JS 侧写的字符串，位次稳定，不随版本变化。

`CapSet` 是这些位的集合。`CapSet::parse` 拒绝拼错的名字，不会把它当成更小的授权；`app_page()` 是应用页面不声明授权时的默认集，只有 `win:read` 与 `win:write`；`subset_of` 用来核对调用者给新窗口的授权没有超出它自己持有的范围。

## 策略

`Policy` 编译启动脚本给的规则：每条规则是一个来源模式加一张允许名单。名单里写权限名、`plugin:<模块>` 或 `*`。请求由 `Ask::Perm` 或 `Ask::Module` 表达，只有来源匹配且名单里有这个名字才放行，`*` 同时覆盖权限与模块。

`Policy::trusted` 只问来源模式是否匹配，用来判断一个页面能不能进应用窗口；`allows` 再问名字。规则编译一次，之后每次请求只走一遍表，不弹提示，也不在请求之间记状态。

`Origin` 是 URL 引擎给出的来源：scheme、host、port、是否 opaque、是否在 fenced frame 里。opaque 与 fenced 的来源不匹配任何模式，`data:` 页面与沙箱 frame 因此拿不到授权。

来源模式里 `*` 可以单独占 scheme 或 port，也可以写成 `*.` 开头的域名，覆盖这个域名之下的一切而排除域名本身。没有写端口的模式只匹配没有端口的来源，协议默认端口按没有端口处理。

## 站点

`Site` 把一个目录当成一个站点，入口是 `Site::new` 时解析一次的根。`read` 收 URL 里的编码路径：逐段解码与校验后接到根上，最后要求文件系统解析出来的位置仍在根内，往上走的路径与指向根外的符号链接都被拒绝。

- 路径以斜杠结尾时回答目录里的 `index.html`；不以斜杠结尾的目录回答 `Dir`，要客户端重定向到带斜杠的路径。
- `Answer::File` 带 MIME、字符集、整个文件的长度与这次要读的字节；`Range` 给出起点与长度，长度为 0 是读到文件末尾。
- `head` 只回答长度，不读正文。正文超过 256 KiB 时回答打开的文件，客户端从那里流式读。
- `Answer::Missing` 带原因与 `denied`：被站点拒绝的路径与文件本来就不存在的路径分开。
- MIME 由扩展名查表，表里没有的类型是 `application/octet-stream`；文本类型带 `utf-8` 字符集。

## C 接口

`ffi` 是这一层唯一的 `unsafe`：C 名字以 `web0_cap_`、`web0_policy_`、`web0_site_` 开头，参数是 `at` 与 `len` 组成的文本跨度，调用方负责指针与长度配对。

能力的查询不分配，返回的文本活得和进程一样久。策略与站点是 Rust 侧分配的不透明句柄，`web0_policy_new`/`web0_site_new` 建，`web0_policy_free`/`web0_site_free` 释放；站点答案里的字节与打开的文件由 `web0_site_answer_free` 归还，单独借出的字节由 `web0_site_bytes_free` 归还。

