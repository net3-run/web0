[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_policy

web0 的策略引擎：回答一个页面能不能用某项权限、能不能导入某个二进制模块。

一张规则表，启动时编译一次，之后只读。规则只写允许，没有被允许的一律拒绝。不弹提示，也不记住选择。

它随客户端在引擎的构建图里编成库，C++ 那边只留一层薄壳。同一份源码也是 cargo 工作区里的包，测试在这里跑。

- [规则](#规则)
- [使用](#使用)
- [接口](#接口)

## 规则

一条规则是一个来源模式，加一份允许的名单。

来源模式写协议、主机与端口。

- `*` 是任意来源。
- `https://example.com` 是精确的来源。端口省略就是不带端口的来源，协议的默认端口与省略是一回事，`https://example.com:443` 是同一条规则。端口只认数字，`0` 不行。别的协议写什么端口就是什么端口。
- `*.example.com` 是任意层级的子域，不含根域。
- 协议与端口也都可以写 `*`，比如 `*://*.example.com:*`。协议写 `*` 时端口照写：`*://example.com:443` 是任意协议的 443 端口，`https://example.com` 算在内。
- 主机不分大小写，写域名、方括号里的地址，或者不写：`file://` 的主机是空的，照 `file://` 写。国际域名写 punycode。

不透明的来源永远不匹配，只得到拒绝：`data:`、沙箱里的框架、`blob:null`。fenced frame 里的请求也一样。

名单里是权限名、`plugin:<模块名>`，或者 `*`。

- 权限名用 Permissions API 的写法，与引擎的 `PermissionType` 一一对应。
- `midi` 与 `midi-sysex` 是两项。引擎默认开着 `BlockMidiByDefault`，`requestMIDIAccess()` 问的是 `midi-sysex`：要放行 MIDI 就写它，只写 `midi` 放不开。
- `plugin:sysinfo` 是导入一个模块，`plugin:*` 是全部已加载的模块。模块名用小写字母、数字与下划线，以字母或下划线开头。
- `*` 是全部。

一次请求的来源匹配上哪些规则，就取这些规则允许的名字的并集。名单可以是空的，它只说明这个来源在表里。

## 使用

```rust
use web0_policy::{Ask, Policy, Rule, Site};

// 谁的页面，在那里可以做什么。规则只写允许，没有规则允许的就被拒绝。
let rule_li = [
  // 应用自己的页面：全部
  Rule { origin: "app://*", allow_li: &["*"] },
  // 一个站点连同它的子域：摄像头，和一个可导入的模块
  Rule { origin: "https://*.example.com", allow_li: &["camera", "plugin:sysinfo"] },
  // 开发服务器上的页面，任何端口
  Rule { origin: "http://localhost:*", allow_li: &["geolocation"] },
];
let policy = Policy::new(&rule_li).expect("the rules are written right");

// 一次请求：页面从哪来，要什么。
let site = Site { scheme: "https", host: "app.example.com", port: None, opaque: false, fenced: false };
assert!(policy.allows(site, Ask::Perm("camera")));
assert!(policy.allows(site, Ask::Module("sysinfo")));
assert!(!policy.allows(site, Ask::Perm("geolocation")));
// 根域不算自己的子域
let apex = Site { host: "example.com", ..site };
assert!(!policy.allows(apex, Ask::Perm("camera")));
```

完整示例在 `examples/rule.rs`。

## 接口

- `Policy::new`：编译规则。第一条写错的规则是错误，错误里带着它是第几条、哪里不对。
- `Policy::allows`：页面能不能得到所求。走一遍规则，遇到第一个是就停。
- `Site`：请求的来源。协议、主机与端口照网址引擎给的写，没有端口是 `None`。它报出协议的默认端口时，引擎当作没有端口。
- `Ask`：页面所求的东西，一项权限或一个模块。
- `Error` 与 `Why`：规则写错时的错误，说第几条、哪里不对。
- C 接口：`web0/include/web0_policy.h`，给客户端的 C++ 用。跨 ABI 的文本跨度是 `Text`，与 `web0_cap`、`web0_site` 各有一份同名的定义：`//web0` 下的 crate 不能互相引用，cargo 工作区也不接受没有 `Cargo.toml` 的共享目录，这是既定的重复。

