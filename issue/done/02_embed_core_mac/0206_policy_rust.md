# 0206 策略引擎：来源通配符与规则表

> 2026-12-09 后续修订：规则不再来自 `client.json` 的 `policy`。启动脚本 `import { allow } from 'web0:app'` 后调 `allow(origin, name_li)` 建立规则，第一次建窗之前编译并冻结；引擎本身不变。见 `issue/todo/16_main_script_capability/1602_capability_model.md` 与 `0207`。

目标包: embed, web0_policy
目标文件: ./embed/rust/policy/src/lib.rs, ./embed/rust/policy/src/error.rs, ./embed/rust/policy/src/ffi.rs, ./embed/rust/policy/src/origin.rs, ./embed/rust/policy/tests/policy.rs, ./embed/rust/policy/examples/rule.rs, ./embed/rust/policy/Cargo.toml, ./embed/rust/policy/README.mdt, ./embed/rust/policy/i18n/zh/README.md, ./embed/include/web0_policy.h, ./embed/client/policy.h, ./embed/client/policy.cc, ./embed/client/permission.h, ./embed/client/permission.cc, ./embed/client/config.h, ./embed/client/config.cc, ./embed/client/window.cc, ./embed/BUILD.gn, ./Cargo.toml, ./Cargo.lock
前置依赖: 0202

## 一、闭环目标

Rust 第一次在 GN 构建图里编进客户端。一张规则表回答一个问题：这个来源能不能做这件事。网页的权限、能导入哪个二进制模块都由它判定，权限委托、媒体入口与以后的 `web0:` 导入检查只留一层薄壳。来源支持通配符，权限细到每一项，默认拒绝，不弹提示。

## 二、核心设计与规范要求

1. 树内 crate。放在 `embed/rust/policy`，包名 `web0_policy`，GN 里是 `//web0:policy`，用 `rust_static_library`（`./engine/src/build/rust/rust_static_library.gni:1`）编，`edition` 取 `2024`，`crate_root` 是 `src/lib.rs`（`./engine/src/build/rust/gni_impl/rust_target.gni:194`）。同一个包是 cargo 工作区的成员。零依赖，写法照 `./skill/rust.md`。`//web0` 下的 crate 不能另起 crate 名，产物按目标名走（`libpolicy_8a1c422b.rlib`）；C 接口带 `unsafe`，目标上写 `allow_unsafe = true`，crate 里是 `#![deny(unsafe_code)]`，只有 `ffi.rs` 打开。
2. C 接口。`embed/include/web0_policy.h` 是 Rust 与 C++ 之间唯一的一面，函数都以 `web0_policy_` 开头，Rust 这边是 `#[unsafe(no_mangle)] extern "C"`。文本用长度加指针传，查询不拷贝：协议、主机、端口和来源是否不透明由 C++ 直接给。
3. 规则表在配置的 `policy` 里：

   ```json
   "policy": {
     "rule_li": [
       { "origin": "app://*", "allow": ["*"] },
       { "origin": "https://*.example.com", "allow": ["camera", "plugin:sysinfo"] }
     ]
   }
   ```

   - 一条规则是一个 `origin` 模式加一份 `allow` 名单，两样都要写。`allow` 可以是空名单，它只说明这个来源在表里。
   - 规则只写允许。一次请求的来源匹配上哪些规则，就取这些规则允许的名字的并集；不在并集里的一律拒绝。没有 `policy` 就是空表，全部拒绝。
   - 写错的规则是配置错误：客户端不起窗口，退出码 2，原因带文件名，指明是第几条规则的哪里不对，比如 ``web0: <文件>: rule 2: `example.org` is not an origin pattern: it has no `://` ``。表在读完文件的地方编译，错误与其它配置错误走同一条路。规则在配置里就写错了形状的（不是对象、缺 `origin`、`allow` 不是字符串的列表）停在那一条：漏掉一条，引擎会把它后面的规则数错。
4. 来源模式：
   - `*` 是任意来源。
   - `https://example.com` 精确匹配。端口省略就是不带端口的来源。网址引擎把省略的端口报成协议的默认端口（`./engine/src/url/scheme_host_port.cc:202`），所以协议的默认端口与省略在引擎里是同一回事，`https://example.com:443` 是同一条规则。默认端口的表与网址引擎保持一致（`./engine/src/url/url_canon_stdurl.cc:122`）：`http`、`ws` 是 80，`https`、`wss` 是 443，`ftp` 是 21。别的协议写什么端口就是什么端口。
   - 端口只认数字，`0` 不行：接口里 `0` 表示没有端口。
   - `*.example.com` 是任意层级的子域，不含根域。
   - 协议与端口都可以写 `*`：`*://*.example.com:*`。协议写 `*` 时端口照写，引擎按请求自己的协议比较：`*://example.com:443` 是任意协议的 443 端口，`https://example.com` 算在内。
   - 主机不分大小写，写域名、方括号里的地址，或者不写（`file://`）。主机照网址引擎给出的形式写，国际域名写 punycode，引擎不转写。
   - 不透明的来源（`data:`、沙箱里的 frame、`blob:null`）永远不匹配任何模式，只得到拒绝。
5. 名字是封闭的词表，写错启动即报错：
   - 网页权限用 Permissions API 的名字，与 `blink::PermissionType` 的枚举值一一对应，对照表在 C++ 这边（`embed/client/policy.cc`）。`camera` 与 `microphone` 同时管 `getUserMedia` 和设备名是否可见。
   - `midi` 与 `midi-sysex` 是两项。Blink 默认开着 `BlockMidiByDefault`（`./engine/src/third_party/blink/common/features.cc:122`），`requestMIDIAccess()` 问的是 `midi-sysex`（`./engine/src/third_party/blink/renderer/modules/webmidi/midi_access_initializer.cc:48`）：要放行 MIDI 的规则写 `midi-sysex`，只写 `midi` 放不开。
   - `plugin:<模块名>` 是导入一个二进制模块，`plugin:*` 是全部已加载的模块。模块名只认小写字母、数字与下划线，以字母或下划线开头。
   - `*` 是全部名字，词表外的名字只有它放行。空的名字谁都不同意，`*` 也不同意：C++ 那边枚举的边界值翻出来就是空名字。
   - C 接口收到的名单里有不是 UTF-8 的名字，同样是写错的规则，错误说第几条（`rule 2: a name of its allow list is not UTF-8`）。来源的指针是空的、来源不是 UTF-8，也是写错的规则。客户端的名字都从 JSON 来，走不到这里，接口两侧照约定对称。
6. 两个入口都只问引擎。权限委托 `Permission`（`./engine/src/content/public/browser/permission_controller_delegate.h:39`）把枚举翻成名字；`getUserMedia` 不经过它，走 `WebContentsDelegate::RequestMediaAccessPermission`（`./engine/src/content/public/browser/web_contents_delegate.h:677`）与 `CheckMediaAccessPermission`（`./engine/src/content/public/browser/web_contents_delegate.h:691`），问的是同一张表，麦克风与摄像头各问各的名字。
7. 判定看发起请求的 frame 或 worker 自己的来源。fenced frame 一律拒绝，三个入口都带着这个标记。
8. 导入二进制模块是两层。`plugin_li` 决定进程加载哪些模块，是上限；规则决定哪个来源能导入已加载的模块。导入检查本身在 0302 实现，问的是 `IsModuleAllowed`，本卡只把它接在引擎上，还没有调用方。
9. 不并进来的：`win:*` 这些能力由主脚本开窗口时按窗口授予，属于 1602，不进这张表。
10. 单进程里 Rust 的 panic 就是客户端崩溃。不 `unwrap`，不 `panic`，不做可能越界的索引。建表出错时 C 接口交回错误，查询一律得到拒绝。
11. 性能。启动时把表编译一次。引擎在判定时不分配内存，开销随规则数线性。请求路径上不解析字符串：C++ 传协议、主机、端口和来源是否不透明。C++ 薄壳问模块时拼一次 `plugin:` 前缀，不在这个承诺里。
12. 日志。页面显式请求一项权限而被拒绝时打一行，写明来源和名字（媒体入口写 `a device`）；只读的状态查询不打，否则默认拒绝下会刷屏。

## 三、测试

- `cargo test -p web0_policy`，集成测试在 `tests/policy.rs`，20 个：
  - 模式：根域与子域、端口写了与省略、协议的默认端口与省略是一回事、协议 `*` 下写了的端口、端口 `*`、协议 `*`、主机大小写、`file://`、IPv6 带端口与不带、不透明来源永不匹配。
  - 求值：多条规则的并集、默认拒绝、名字 `*`、空 `allow`、空名字谁也不同意、词表外的名字只有 `*` 放行。
  - 词表：未知名字报错并带原名，`plugin:` 后面的名字不合法报错，`plugin:*` 放行任意模块，词表有序且无重复，每个名字建表都通过。
  - 写错的模式：没有 `://`、`*` 站错位置、空标签、端口越界、`+80`、`0`、括号没闭合等，逐个是错误；第一条错的规则是错误，错误文案逐字对。
  - C 接口：建表、查询、默认端口、名单缺失、空的来源指针、非 UTF-8 的来源、协议与 allow 名字、建表出错时查询得到拒绝、错误缓冲截断不劈开字符。
- 端到端，客户端 `--test`，页面 `perm.html` 与 `perm_ask.html`：
  - 不写 `policy`：各项查询全部 `denied`。
  - 一条规则放行一个来源的 `camera`：同来源的 `geolocation` 仍 `denied`，设备名只有摄像头可见（`audioinput:blank,videoinput:named,audiooutput:blank`）。换成 `microphone`，音频设备可见，摄像头不可见。
  - `http://*.localhost:18766` 的规则：`app.localhost` 得到允许，`localhost` 根域被拒绝。
  - 跨源 iframe 按自己的来源判定：只认 `127.0.0.1` 的规则带不到 `localhost` 的框架，`*` 的规则到得了框架。
  - 多条规则取并集，空名单的规则只把来源放进表里。
  - 显式请求被拒绝时各打一行日志：geolocation、notifications、midi-sysex、设备。
  - 规则放行 `notifications` 时 `Notification.requestPermission()` 回 `granted`。
  - 带模块名的规则（`plugin:*`、`plugin:sysinfo`）配置能读。
  - 写错的规则退出码 2：来源模式写错、权限名写错、模块名写错、`policy` 的形状写错，原因带文件名与第几条。第一条不是对象的规则停在那一条，不再往下报。
  - 没有做到端到端的一项：协议的默认端口。本地的测试服务在 18766，80 与 443 要 root 才能监听，这一条只有引擎的测试，加上读 `SchemeHostPort` 的源码。
- 构建与依赖：`bun script/build.js` 退出码 0，`gn check //web0:web0_client` 通过。

## 四、相对参考路径

- `./engine/src/build/rust/rust_static_library.gni:1`
- `./engine/src/build/rust/gni_impl/rust_target.gni:194`
- `./engine/src/build/rust/gni_impl/rust_target.gni:226`
- `./engine/src/crypto/BUILD.gn:25`
- `./engine/src/content/public/browser/permission_controller_delegate.h:39`
- `./engine/src/content/public/browser/permission_request_description.h:20`
- `./engine/src/content/public/browser/web_contents_delegate.h:677`
- `./engine/src/content/public/browser/web_contents_delegate.h:691`
- `./engine/src/content/browser/renderer_host/media/media_stream_ui_proxy.cc:192`
- `./engine/src/content/browser/media/media_devices_permission_checker.cc:66`
- `./engine/src/url/scheme_host_port.cc:202`
- `./engine/src/url/url_canon_stdurl.cc:122`
- `./engine/src/third_party/blink/common/features.cc:122`
- `./engine/src/third_party/blink/renderer/modules/webmidi/midi_access_initializer.cc:48`

## 五、验收标准与执行命令

- `bun script/build.js`、`gn check //web0:web0_client`、`./test.sh`、`./sh/clippy.sh` 全部通过，`cargo test -p web0_policy` 全绿，上述端到端用例全过。
