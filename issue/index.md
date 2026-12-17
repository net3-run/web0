# web0 架构与裁剪总纲

`web0` 是一个基于 Chromium `160.0.8195.35` 的 `//content` 的剪裁版浏览器客户端，加一套把 Rust 函数注入 V8 的插件 SDK。应用的入口是一个主脚本：它跑在自己的 isolate 与线程上，所在目录就是站点 `app://localhost/` 的根；启动后由它创建初始窗口，加载哪个本地文件或网址也由它 `open`/`load`，页面不是命令行入口。默认和 Chrome 一样兼容网页，去掉了 Chrome 的界面层与只为浏览器服务的东西；要更小的体积就按特性自己编译。五个平台都是单进程多线程。插件是 Rust 写的动态库，页面里的 JS 直接调用，支持同步直调、异步与零拷贝的二进制。创建窗口、切形态、拖拽这些函数以 `web0:window`、`web0:app` 模块导入到允许的来源，每一次调用都按调用者身份与窗口被授予的能力放行或拒绝（第十节）。

## 一、目标与度量

| 维度 | 目标 | 说明 |
|---|---|---|
| 进程模型 | 5 平台统一单进程多线程 | UI、IO、进程内渲染线程、进程内 GPU 线程；没有崩溃隔离 |
| 网页兼容 | 默认构建与 Chrome 一致 | 默认是 `preset-full,jit`；每个可选特性关一个少一个能力，以行为验收 |
| 插件调用 | 同步直调、异步、零拷贝 | 慢路径不序列化、不分配；桌面与 Android 的热函数走 V8 快速调用；数字以 1202 为准 |
| 启动 | 主脚本即配置 | 入口是一个 JS 文件：它的目录就是站点 `app://localhost/` 的根，应用名、插件清单、权限与每个窗口都由它 `import` `web0:app`、`web0:window` 后设置；页面不是命令行入口，加载哪个 HTML 由脚本决定；没有第二份配置文件；冷启动数据进 1202 |
| JIT | 桌面与 Android 开，iOS 禁用 | 三档见第四节；无 JIT 时快速调用不生效，全部走慢路径 |
| 体积 | 随特性递减 | 基线登记在 0201，每张裁剪卡以产物体积差验收；`opt-size` 再压一档 |

## 二、总体架构与仓库目录规划

```mermaid
flowchart LR
  subgraph JS["JS，每条线程有自己的 isolate"]
    NS["页面 JS：import ... from 'web0:window'、'web0:app' 或 'web0:<插件>'"]
    MAIN["主脚本：应用的入口，自己的线程"]
  end
  subgraph Client["客户端 web0，C++，挂成 //web0"]
    RT["主脚本运行时：isolate 与 ES 模块加载器"]
    HOST["插件宿主：注入、轮询异步与宿主服务"]
    POLICY["策略：调用者身份、能力、窗口类别"]
    WIN["窗口管理器、原生窗口与页面加载，只在 UI 线程"]
  end
  subgraph Engine["单进程多线程 Chromium 内核"]
    CONTENT["//content 与 Blink"]
    NET["//net、存储、媒体"]
  end
  subgraph Plugin["插件动态库，Rust"]
    SDK["web0_plugin SDK 与过程宏"]
    USER["用户的函数"]
  end
  MAIN --- RT
  NS -->|V8 回调| HOST
  RT -->|V8 回调| HOST
  HOST <-->|C ABI，web0_plugin.h| SDK
  USER --- SDK
  HOST -->|异步投递到 UI 线程| POLICY
  POLICY --> WIN
  HOST -->|wake 回原线程| JS
  WIN --> CONTENT --> NET
```

仓库目录不使用英文复数，多值集合用 `_li` 后缀。目录按「给谁用」分层：应用与插件开发者只碰 `crate/sdk/`、`app/` 与将来的 `web0` CLI；脚手架工具链在 `crate/tool/`；Chromium 的维护（补丁、同步、参数、构建）在 `patch/` 与 `script/`；给 AI 用的开发闭环（离屏出图、协议驱动、视觉测试）在 `crate/dev/` 与每个应用的 `test/`。

```text
web0/
├── Cargo.toml                  # workspace 成员: crate/*/*、app/*（应用自带的插件包）与 embed/rust/*
├── patch.js                    # Bun CLI 主入口 (--apply / --check / --revert)
├── patch/                      # 给 Chromium 打补丁
│   ├── lib/                    # 引擎: 规则、登记、计划与报告
│   └── rule/                   # 规则模块, 按上游子系统一个文件 (buildMount.js, contentGn.js, wasmTrim.js …)
├── script/                     # 仓库内部的 Chromium 同步、裁剪、基准脚本, 入口在根, 逻辑在 lib/
├── tool/                       # 规划、引用与特性矩阵校验的入口, lib/ 是各检查的纯函数
├── lib/                        # 全仓脚本共享: path, arg, cmd, md, graph, sha, host, depot
├── template/
│   ├── app/                    # 应用模板: web0.nt, ui/, AGENTS.md, test/ (视觉测试), cross/ (Dockerfile, ci.yml)
│   └── plugin/                 # 独立插件工程模板
├── app/                        # 示例与参考应用: 清单、页面、自带的插件包
│   ├── sysinfo/                # 系统信息面板, 跨 10 个目标的参考应用 (1505)
│   │   ├── web0.nt
│   │   ├── ui/                 # 页面, 纯 JS 的 ESM
│   │   ├── asset/logo.svg
│   │   ├── src/                # 插件: sysinfo 的采样与 SDK 绑定
│   │   └── test/               # 视觉测试脚本与每个目标的基准图
│   └── pet/                    # 电子宠物: 主脚本入口、多窗口、无边框、托盘 (1306)
├── embed/                      # 客户端与插件宿主，挂成 //web0：Rust 写判定，C++ 与 ObjC 写接 //content 和平台的薄壳
│   ├── BUILD.gn                # web0 可执行 / web0_engine 动态库 / web0_engine_static 静态库
│   ├── web0.gni                # 全部 web0_* 构建参数，只有 declare_args（由特性表生成）
│   ├── web0_flag.gni           # 同一组参数的 buildflag 字符串
│   ├── include/                # web0_plugin.h (插件 C ABI), web0_engine.h (引擎库的 C 启动入口), web0_policy.h (策略引擎的 C 接口)
│   ├── rust/                   # 树内 Rust crate：随客户端在 GN 构建图里编的判定逻辑，也是 cargo 工作区成员
│   │   ├── conf/               # 已删除：入口即配置，由 0208 取代 (0207)
│   │   └── policy/             # web0_policy: 来源通配符与规则表，规则由启动脚本的 allow 建立 (0206)
│   ├── client/                 # 启动、单进程、开关、配置、协议、离屏、窗口管理：把 //content 与平台的调用转给 rust/
│   │   └── host/               # 主脚本运行时: 线程、isolate、ES 模块加载器、渲染器预热 (1601)
│   ├── plugin/                 # 插件宿主、内置模块与宿主服务
│   ├── patch/                  # add 规则复制进源码树的新文件
│   ├── res/                    # 资源装载
│   └── platform/               # mac / linux / win / android / ios 的原生窗口与消息循环
├── engine/                     # Chromium 源码与同步配置（源码不进本仓库）
│   ├── .gclient
│   ├── chromium.ver            # 钉 Chromium 发行 tag
│   ├── src/                    # 源码检出，远端为 AtomGit net3 fork；src/web0 软链到 ../../embed
│   ├── patch_state.json        # patch.js 的内容指纹状态
│   └── out/                    # 按 <build_key> 隔离的 GN/Ninja 构建目录
├── crate/                      # Rust 工作区，包名带 web0_ 前缀，目录名不带；按读者分四组
│   ├── sdk/                    # 应用与插件开发者链接的
│   │   ├── plugin_sys/         # web0_plugin_sys: 插件 C ABI 的 Rust 声明
│   │   ├── plugin/             # web0_plugin: SDK
│   │   └── plugin_derive/      # web0_plugin_derive: 过程宏
│   ├── builtin/                # 随仓库发布的插件，客户端内核不链接
│   │   └── tray/               # web0_plugin_tray: web0:tray
│   ├── tool/                   # 脚手架工具链，零 Bun 依赖
│   │   ├── cfg/                # web0_cfg: web0.nt、10 个目标、build_key；不再生成应用配置
│   │   ├── icon/               # web0_icon: SVG 智能裁剪与 5 端图标与产品图
│   │   ├── engine/             # web0_engine: 预构建引擎的缓存、校验与源码重编
│   │   ├── pack/               # web0_pack: 5 端组包、签名与交叉编译调度
│   │   └── cli/                # web0_cli: 统一脚手架 CLI，二进制 web0
│   └── dev/                    # 开发自动化，不随应用发布
│       ├── cdp/                # web0_cdp: DevTools 协议客户端，二进制 web0-cdp (1503, 1504)
│       └── plugin_example/     # web0_plugin_example: 宿主测试用的插件
└── issue/                      # 开发规划总纲与任务卡片
```

脚本只有入口放在各目录的根上，入口只管命令行与打印；其余代码都在该目录的 `lib/` 里，按职责一个文件，纯函数与读写文件的函数分开。跨目录共用的代码放仓库根的 `lib/`：`path` 是仓库路径，`arg` 是命令行与错误打印，`cmd` 执行命令，`md` 解析 Markdown 的表格与引用，`graph` 求可达集，另有 `sha`、`host`、`depot`。新脚本先看这里有没有现成的，再写新的。

## 三、Rust Crate 边界与依赖规则

1. `web0_plugin_sys`（`crate/sdk/plugin_sys`）：只有 `#[repr(C)]` 的类型、两张函数表与状态码，与 `embed/include/web0_plugin.h` 逐字段对应。不依赖其它 crate。
2. `web0_plugin`（`crate/sdk/plugin`）：安全封装，含 `Env`、值、缓冲、句柄、异步、错误，以及测试用的假宿主。只依赖 `web0_plugin_sys`，不依赖 serde 与 tokio。
3. `web0_plugin_derive`（`crate/sdk/plugin_derive`）：过程宏，依赖 `proc-macro2`、`quote` 与 `syn`；`web0_plugin` 只是 dev-dependencies，供 trybuild 夹具用，运行时不需要它。
4. 内置模块与官方插件的边界（2006）：客户端内核只带两个内置模块（Core Builtin），其余一切能力都是随仓库发布的独立 Rust 插件（Official Plugins），由启动脚本按需 `loadPlugin`，不进默认闭包。
   - Core Builtin 只有 `web0:window` 与 `web0:app`，不是随包发布的 Rust 插件：模块表与导出在 `embed/plugin/builtin.cc`（1303、1603），依赖 V8 模板与宿主服务的胶水，属第 10 条「留 C++」的范围。`web0:window` 只在桌面平台存在；`web0:app` 给主脚本参数、路径、权限声明、保活与生命周期事件，移动端多一个 `load`。两者是保留的模块名，不用配置，以 ESM 导入。判定红线：只有和 `//content` 生命周期、窗口树、启动参数或 OS 应用级入口强耦合的原语才进内置模块——窗口的建立、形态与事件，`arg_li`、`exe_dir`、`allow`、`loadPlugin`，`before_quit`、`window_all_closed`、`new_window`、`unresponsive`、`error`、`open_url` 这些应用级事件，以及 OS 标准应用目录 `dir(kind)`；`app_dir` 仍是站点根（入口脚本目录），与 `dir(DATA)` 等 OS 目录是两回事。
   - Official Plugins 是 `crate/builtin/` 下的独立插件 crate，客户端内核不链接：现只有 `web0_plugin_tray`（`crate/builtin/tray`，托盘 `web0:tray`），`shortcut`、`dialog`、`store`、`fs` 等将来都落在这里，一律基于 `web0_plugin` SDK、只依赖 `sdk/`；`web0_plugin_example`（`crate/dev/plugin_example`）是宿主测试用的插件，不随应用发布，不在本清单。判定红线：不需要 `//content` 内部状态、能用插件 ABI（函数表加事件通道）表达的能力一律不进内置模块，内置模块也不为它们保留模块名。
5. 脚手架与打包工具链（5 个 crate，收口面向应用开发者的全流程，零 Bun 依赖）：
   - `web0_cfg`（`crate/tool/cfg`）：只负责 NestedText `web0.nt`（`serde_nt`）、10 个跨端目标枚举（`strum`）与 `build_key`；应用的行为配置在启动脚本里，它不生成第二份配置文件；
   - `web0_icon`（`crate/tool/icon`）：用 `resvg`/`tiny-skia`，纯 Rust 完成 SVG 裁剪与 5 端图标/自定义产品图生成；裁剪参数由调用方从清单取值传入，不依赖 `web0_cfg`，也就不带 serde；
   - `web0_engine`（`crate/tool/engine`）：基于 `web0_cfg`，管理预构建引擎镜像缓存/校验、本地 `--engine-dir` 与 `rebuild` 源码重编桥接；
   - `web0_pack`（`crate/tool/pack`）：编排 `web0_cfg` / `web0_icon` / `web0_engine`，负责 5 端打包签名、静态壳生成与 `docker` + `cargo-zigbuild` 混合调度；
   - `web0_cli`（`crate/tool/cli`，二进制 `web0`）：基于 `clap_args` 串联上述各层并内嵌 `template/` 模板。
6. `web0_cdp`（`crate/dev/cdp`，二进制 `web0-cdp`）：DevTools 协议客户端（1503），连任何 Chromium 的远程调试端点，发命令、收事件、截图、按脚本走一遍页面（1504）。端口与管道两种连接，一个连接一条线程，阻塞读写，不带异步运行时。不依赖 SDK，也不依赖引擎，对着系统里的 Chrome 就能开发。1407 之后它成为 `web0 dev` 的实现。
7. 应用是一个包：`web0_app_<名字>`（`app/<名字>`），`cdylib` 加 `rlib`，清单、页面、图标与视觉测试并列在包的旁边；一个应用带多个插件时包放在 `plugin/<名字>/` 下（0107）。`app/sysinfo` 是参考应用（1505），`app/pet` 是多窗口与托盘的示例（1306）。
8. 依赖方向是硬规则：`sdk/` 只在自己内部依赖（`plugin` 依赖 `plugin_sys`，`plugin_derive` 的 `web0_plugin` 只在 dev-dependencies 里）；`builtin/`（现只有托盘）与 `app/` 只依赖 `sdk/`；`tool/` 不依赖 `sdk/`，它构建插件靠调用 cargo；`dev/` 不依赖 `sdk/` 与 `tool/`。
9. 客户端与插件宿主尽量用 Rust。判定逻辑和不带界面的状态写成树内 crate，放在 `embed/rust/<名字>`，包名 `web0_<名字>`，由 GN 用 `rust_static_library` 编进客户端；接 `//content` 的委托与观察者、`ContentMainDelegate` 的启动与关停、平台界面（AppKit 等）和 V8 绑定胶水留 C++ 与 ObjC，每个能力只留一层薄壳。同一条源码也是 cargo 工作区的成员，`./test.sh` 跑它的测试。
   - 树内 crate 的依赖只能取 `engine/src/third_party/rust/` 里已有的 crate，默认写零依赖的。
   - `//web0` 下 GN 不接受自定义 crate 名，名字由目标名与目录散列拼出。源码不引用自己的包名，`cargo test` 的集成测试在 `tests/` 里引用。
   - 单进程里 Rust 的 panic 就是客户端崩溃：不 `unwrap`，不 `panic`，不做可能越界的索引；出错时 C 接口返回错误码，判定类的接口返回拒绝。
   - 这条规则之前的卡片，目标文件写的是 C++，认领时按它改写。
10. 哪些用 Rust，哪些留 C++：
   - 用 Rust：策略引擎（0206），入口与站点根的解析（0208），`app://` 的路径映射（0205），导航与下载的策略（1602、0606、0607），卡片的自动化驱动（1504 起，基于 `web0_cdp`）。
   - 留 C++ 与 ObjC：`//content` 的委托虚函数与观察者，启动与关停顺序，AppKit 等平台界面，V8 模板与绑定；插件宿主的登记表、重名校验与导入解析（0302）与窗口管理器的簿记（1301）也在 C++ 里，它们贴着 V8 模板与宿主服务，没有可单独取出的判定。
11. 平台差异只住在两处，按「谁做什么」分三层，不按平台拆：
   - 判定：Rust，树内 crate（`embed/rust/<名字>`），没有平台代码，`cargo test` 直接测。`#[cfg(target_os = "…")]` 只用在判定层里少量的事实上（入口的缺省名、键位的名字），一个平台一个小模块，不用来写界面。
   - 接 `//content`：C++，`embed/client/`。委托、观察者、配置、文件选择、缩放，桌面与移动共用同一份。文件里不写平台的条件编译（`BUILDFLAG(IS_MAC)` 一类），要平台做事就经 `embed/platform/` 下的接口。
   - 窗口系统：C++、ObjC 或 Java，`embed/platform/<平台>/`。原生窗口、消息循环、菜单，一个平台一个目录，由 `embed/BUILD.gn` 的 `if (is_mac) sources += […]` 选文件；公共的只有 `embed/platform/` 下的接口头（现在是 `native_window.h`）。
   - 不用 cargo feature 做平台或工具包的选择（Linux 上 GTK 还是 portal 由 `//ui` 自己挑），不为平台各建一个 crate，不在运行时按平台挑实现。运行时换实现的只有测试模式（`--test` 下的内存剪贴板、只写日志的文件对话框）。
   - 界面代码不写成 Rust：GN 构建里的 Rust 只能依赖 `engine/src/third_party/rust/` 里已有的 crate，那里没有 `objc2`、`jni`、`gtk`。
   - 嵌入方不自己做的界面：右键菜单、JS 对话框（`alert`、`confirm`、`prompt` 与离开确认）、查找面板。右键没有菜单，页面要自己的菜单就处理 `contextmenu` 事件；对话框由 `//content` 立即回答（`alert` 返回、`confirm` 得 `false`、`prompt` 得 `null`、离开确认放行）；查找留给 JS 接口（`WebContents::Find`）。Electron 与移动端的 WebView 缺省也如此。应用要自己的对话框，由主脚本一侧的卡去提，不在内核里做面板。

仓库内部维护 Chromium（同步、打补丁、GN/Ninja、升级、基准）保留在 Bun `script/`；面向最终用户的脚手架、插件构建、图标裁剪与 5 端打包统一收口到 Rust `web0` CLI。脚本遵守 `./skill/js.md`，Rust 遵守 `./skill/rust.md`，代码注释用英文。页面与插件开发全程纯 JS（不用 TS），构建时产出 JSDoc `.js` 存根供编辑器补全。

## 四、原子化特性总矩阵

原子特性默认全部关闭。裁剪机制分四种：

- Core：只改 `embed/`，不动上游。
- Tier A：上游 `declare_args` 的 GN 参数，零补丁。
- Tier B：`patch/rule/*.js` 把上游硬编码改成受 `web0_*` 参数控制，或改静态模块清单。
- Tier C：深入 Blink core、`//net` 或 Skia 的补丁。
- Tier A + Tier B：参数是上游的，但单独设了链接不过，要配一个补丁才生效，见第八节第 15、19 条（`wasm`、`websocket`）。
- 运行期：客户端的策略，不影响编译产物。

一个能力进不进矩阵，按三条判定：网页可见、应用可能要也可能不要、能在一条模块族内干净剥离，三条都满足才是可选特性，默认关闭。关掉就大面积坏网页的是核心，始终编入；依赖 Google 后端、`chrome/` 层或商业授权、客户端无从实现的是永久关闭，不设特性。逐类的结论见第九节。

<!-- feature:start -->
| 类别 | 特性 | 机制 | 裁剪方式 | 负责卡 |
|---|---|---|---|---|
| 体积与资源 | `opt-size` | Tier A | `optimize_for_size`：C++ 换 `-Os`、Rust 换 opt-level `s`，上游随之去掉 alloc token 加固；不进预设 | 0401 |
| | `ext-res` | Core | `embed/res` 外置 mmap，替代 zstd 内嵌 | 0404 |
| | `intl-icu` | Tier A | `v8_enable_i18n_support` | 0403, 0704 |
| | `temporal` | Tier A | `v8_enable_temporal_support` | 0403 |
| 执行引擎 | `jit` | Tier A | `v8_enable_lite_mode = !jit`，`v8_jitless` 与 Sparkplug/Maglev/TurboFan 随之推导 | 0403, 0502 |
| | `jit-baseline` | Tier A | `v8_enable_turbofan = false`，只留 Sparkplug | 0501 |
| | `wasm` | Tier A + Tier B | `v8_enable_webassembly`，无 TurboFan 时加 `v8_enable_drumbrake`；Blink 的脚本流式加载器无条件引用 V8 的流式编译类，参数关掉后链接失败，`patch/rule/wasmTrim.js` 把引用包进开关 | 0403, 0502 |
| 开发与自动化 | `devtools` | Tier B | 前端资源包 4.45 MB 随开关进不进 pak，远程调试端口与管道只在这种构建里认；按符号名归属到后端的代码约 1.7 MB，留在产物里 | 0606, 1501 |
| | `offscreen` | Core | 窗口不上屏照样出帧，`--screenshot` 落盘；macOS 用 `//content` 自带的「视图没有窗口」形态，零补丁 | 1502 |
| | `dev` | Core | 启动脚本热重启：stdin 行协议触发的 `ReloadHostScript`，全在客户端，引擎二进制零变化；不进预设 | 2005 |
| 网络协议 | `net-http` | 运行期 | 客户端拒绝 `http(s)` scheme；BoringSSL 是 `//base` 硬依赖，无法编译期剔除 | 0701 |
| | `http3-quic` | Tier C | `patch/rule/netTrim.js`，上游没有 QUIC 编译开关，WebTransport 随它进退 | 0701 |
| | `websocket` | Tier A + Tier B | `enable_websockets` 只关 `//net` 传输，Blink API 仍在；DevTools 的 HTTP 处理器无条件用 `net::HttpServer`，参数关掉后链接失败，`patch/rule/websocketTrim.js` 把 `//net` 的服务端源文件挪到开关之外 | 0403 |
| | `webrtc` | Tier B | `patch/rule/blinkMedia.js`，上游已无 `enable_webrtc`；蕴含 `media-capture` | 0604 |
| | `brotli` / `zstd` | Tier A | `disable_brotli_filter` / `disable_zstd_filter` | 0403 |
| | `mdns` / `net-reporting` / `kerberos` | Tier A | `enable_mdns` / `enable_reporting` / `use_kerberos`，三个上游在桌面默认开启的网页能力 | 0405 |
| 图像解码 | `img-png` / `img-jpeg` / `img-webp` / `img-gif` / `img-bmp` / `img-ico` | Tier B | `patch/rule/imgDecoder.js`，六种格式上游无条件编译 | 0601 |
| | `img-avif` / `img-jxl` | Tier A | `enable_dav1d_decoder` / `enable_jxl_decoder` | 0402 |
| | `svg` | Tier C | `patch/rule/blinkSvg.js` | 0702 |
| 图形渲染 | `canvas2d` | Tier C | `patch/rule/blinkCanvas.js` | 0703 |
| | `webgl` / `webgpu` | Tier B | `patch/rule/blinkMisc.js` | 0605 |
| | `software-gpu` | Tier A | `enable_swiftshader`，桌面上被根构建图锁住，见第九节 | 0503 |
| | `webxr` | Tier A | `enable_vr` | 0405 |
| Worker 存储 | `web-worker` / `shared-worker` | Tier C | `patch/rule/blinkCoreMisc.js`，两者都在 Blink core 的 workers | 0705 |
| | `service-worker` | Tier B | `patch/rule/blinkWorker.js` | 0603 |
| | `storage-indexeddb` / `storage-local` / `storage-cookie` / `storage-cache` / `storage-opfs` | Tier B | `patch/rule/blinkStorage.js` | 0602 |
| | `push` / `background-sync` | Tier B | `patch/rule/blinkIdentity.js` 裁 `content/browser` 的 push_messaging、background_sync、background_fetch 与对应模块 | 0607 |
| | `prerender` | Tier B | `patch/rule/blinkIdentity.js` 裁 `content/browser/preloading` | 0607 |
| 音视频 | `web-audio` / `media-audio` / `media-video` | Tier B | `media-audio` 关 `media_use_ffmpeg` 与 `media_use_symphonia`，`media-video` 关 `media_use_libvpx`、`enable_ffmpeg_video_decoders` 与 `enable_libaom`；`patch/rule/blinkMedia.js` 再裁元素与 Web Audio | 0604 |
| | `media-proprietary` | Tier A | `proprietary_codecs` 加 `ffmpeg_branding = "Chrome"` | 0402 |
| | `media-capture` / `media-recorder` / `webcodecs` | Tier B | `patch/rule/blinkMedia.js`，采集、录制与编解码是播放之外的三个独立能力 | 0604 |
| | `speech` | Tier B | `patch/rule/blinkMedia.js`，上游没有 `enable_web_speech` | 0604 |
| 文档系统 | `pdf` / `printing` | Tier A | 暂无参数：PDFium 本来就不在 `//content` 的链接图里，`enable_pdf` 与 `enable_printing` 在桌面上被根构建图锁住，见第九节 | 0402 |
| | `spellcheck` | Tier B | `patch/rule/upstreamFlag.js`，`enable_spellcheck` 不是 `declare_args` | 0606 |
| | `mathml` / `xslt` | Tier C | `patch/rule/blinkCoreMisc.js`，两者都在 Blink core | 0705 |
| | `accessibility` | Tier B | `patch/rule/blinkMisc.js` 裁 `content/browser` 侧序列化与平台桥 | 0605 |
| 系统能力 | `clipboard` / `drag-drop` / `file-dialog` | Core | 客户端按特性编译系统剪贴板、拖放与文件选择 | 0204 |
| | `geolocation` / `notification` | Tier B | `patch/rule/blinkMisc.js` 裁 `content/browser` 后端 | 0605 |
| | `webauthn` / `download` | Tier B | `patch/rule/blinkIdentity.js` 裁 `content/browser` 的 webauth、download 与 `components/webauthn`、`components/download` | 0607 |
| | `device-bound-session` | Tier A | `enable_device_bound_sessions` 加 `enable_bound_session_credentials`，网络侧与浏览器侧一起开关 | 0607 |
| 外设与传感器 | `gamepad` / `bluetooth` / `usb` / `hid` / `midi` / `sensor` | Tier B | `patch/rule/blinkDevice.js`，每个特性是一个 Blink 模块加一个设备服务后端；`usb` 含 Web Serial，`sensor` 含方向、唤醒锁、振动等小模块 | 0608 |
| | `compute-pressure` | Tier A | `enable_compute_pressure`，`services/device` 的计算压力服务 | 0608 |
| 机器学习 | `webnn` | Tier A + Tier B | `webnn_use_tflite` 等三个后端参数一起翻转；WebNN 服务仍链接 TFLite 与 xnnpack（闭包里 1017 个目标文件），`patch/rule/upstreamFlag.js` 才能摘掉 | 0405, 0606 |
| | `built-in-ai` | Tier A + Tier B | `use_on_device_model_service` 之外，Blink platform 的语言检测与 `content/utility` 无条件链入 LiteRT，`patch/rule/upstreamFlag.js` 才能摘掉 | 0405, 0606 |
| 运行诊断 | `crash-reporter` | Core | 客户端按特性链接 `//components/crash/core/app`，content 自身不依赖它 | 0609 |
| 平台 | `dbus` / `udev` / `gio` | Tier A | `use_dbus` / `use_udev` / `use_gio` | 0802 |
| | `macos-private-api` | Core | 客户端自己的签名与授权选择 | 0204 |
<!-- feature:end -->

预设给常见的裁剪组合起名字。预设不含 `jit`：特性无法按目标平台条件启用，而 iOS 禁止 `jit`，需要时显式追加，如 `preset-standard,jit`。预设也不含 `opt-size`：它把代码生成换成体积优先，只求最小时与预设叠加，如 `preset-minimal,opt-size`。默认构建等于 `preset-full,jit`。

<!-- preset:start -->
| 预设 | 包含 |
|---|---|
| `preset-minimal` | `canvas2d`、`img-jpeg`、`img-png`、`net-http`、`storage-local` |
| `preset-standard` | `preset-minimal`、`brotli`、`clipboard`、`drag-drop`、`file-dialog`、`img-gif`、`img-webp`、`intl-icu`、`storage-cache`、`storage-cookie`、`storage-indexeddb`、`svg`、`wasm`、`web-worker`、`websocket`、`webauthn`、`download`、`zstd` |
| `preset-full` | `preset-standard`、`accessibility`、`background-sync`、`bluetooth`、`devtools`、`gamepad`、`hid`、`http3-quic`、`img-avif`、`img-bmp`、`img-ico`、`img-jxl`、`kerberos`、`mdns`、`media-audio`、`media-capture`、`media-recorder`、`media-video`、`midi`、`net-reporting`、`pdf`、`printing`、`prerender`、`push`、`sensor`、`service-worker`、`shared-worker`、`storage-opfs`、`usb`、`web-audio`、`webcodecs`、`webgl`、`webgpu`、`webrtc`、`webxr` |
<!-- preset:end -->

特性之间的蕴含关系统一声明在特性表 `script/lib/featureTable.js`，由 `tool/featureMatrixCheck.js` 与本节对账：

- `http3-quic`、`websocket`、`brotli`、`zstd`、`mdns`、`net-reporting`、`kerberos` 依赖 `net-http`。
- `webrtc` 依赖 `media-capture`、`media-audio` 与 `media-video`；`media-capture` 与 `webcodecs` 依赖 `media-audio` 与 `media-video`；`media-video` 依赖 `media-audio`；`media-recorder` 依赖 `media-capture`；`media-proprietary` 依赖 `media-audio` 与 `media-video`。
- `img-ico` 依赖 `img-png` 与 `img-bmp`。
- `shared-worker`、`service-worker` 依赖 `web-worker`；`push`、`background-sync` 依赖 `service-worker`；`jit-baseline` 依赖 `jit`。
- `webnn`、`built-in-ai` 与 `crash-reporter` 不进预设：前两个各带一个机器学习能力，最后一个由开发者决定是否接管崩溃。
- iOS 上游不编译的 `kerberos` 与 `webxr` 登记在特性表的平台约束里，生成器在 iOS 目标上不写与平台默认冲突的值，所以它们可以进预设。

## 五、构建流程与 build_key

1. 确定性 `build_key`：`<chromium_ver>-<target_triple>-<sha256_12(sorted_features)>`。参与散列的是全部激活特性去掉预设与 `macos-private-api`，去重排序后以逗号连接；`<chromium_ver>` 取 `engine/chromium.ver` 钉的发行 tag。由 `script/gnGen.js` 计算，测试向量钉在 `script/build_key_vector.json`。
2. 仓库内三步构建：`bun script/chromiumSync.js --init --sync` 拉源码并建软链；`bun patch.js --apply` 按锚点打补丁；`bun script/build.js --features <列表>` 生成 `args.gn`、跑 `gn gen` 与 `ninja`，两个工具都取源码树自带的版本（0201）。输出目录按 `build_key` 隔离，同一特性组合增量编译。
3. 应用脚手架三模式（P14）：面向应用开发者提供 `dylib`（预构建引擎动态库 + 插件动态库）、`static`（预构建引擎静态库 + 插件静态直连编成单文件可执行程序）与 `rebuild`（源码按 `web0.nt` 原子特性裁剪重编引擎）三种模式；预构建引擎支持本地缓存、可配远端镜像、`--engine-dir` 本地目录与 `web0 engine pack` 自建分发包；交叉编译提供基于 `ghcr.io/rust-cross/cargo-zigbuild:latest` 叠加 `cargo-xwin` 与 Android NDK 的混合容器模板（macOS 宿主机本机出 macOS/iOS，Linux/Win/Android 走容器）。
4. `args.gn` 由四部分组成：共享基线与永久剔除清单（`script/lib/baseGn.js`，0401）、每个特性一条 `web0_*`、挂载行 `root_extra_deps`、按目标平台生效的参数。`use_thin_lto` 不写，客户端由 GN 做最终链接，取上游 official 构建的默认值。
5. 平台约束在生成前执行：目标是 iOS 而激活特性含 `jit`，以数值错误码终止，`jit-baseline` 蕴含 `jit` 所以一并被拒；`wasm` 开而没有 TurboFan 时自动加 `v8_enable_drumbrake`。
6. 补丁常驻，特性开关只改 `args.gn`，不按特性重新打补丁。同步会清掉补丁，所以每次同步之后都要重新 `--apply`。
7. AI 开发闭环（P15）：页面改完不用开窗口。客户端带 `offscreen` 时不上屏照样出帧，`web0-cdp run <脚本>` 以 `--offscreen` 起客户端、按 NestedText 脚本走一遍页面、截图并与基准图比对，AI 读图自检（1504）。`web0_cdp` 只依赖 DevTools 协议，页面开发阶段用系统 Chrome 的 headless 顶替客户端。多机出 10 个目标的图由 `rs.test` 调度（1506）。

## 六、五平台对照

| 平台 | 客户端形态 | 窗口宿主 | 合成路径 | 插件库形态 | 窗口形态与托盘（P13） |
|---|---|---|---|---|---|
| macOS | app bundle | `NSWindow` 加页面的原生视图，同 content_shell | IOSurface 加 CAMetalLayer 加 Dawn Metal | `.dylib`；启用 Hardened Runtime 且加载第三方签名的库时，要 `disable-library-validation` 授权 | 多窗口、无边框、透明、置顶、穿透、程序化移动；托盘 `NSStatusItem` |
| Windows | `web0.exe` 加资源 | `views::Widget` | DirectComposition 加 Dawn D3D | `.dll` | 多窗口、无边框、透明（不可缩放）、置顶、不进任务栏、穿透、程序化移动；托盘 `Shell_NotifyIconW` |
| Linux | `web0` 加资源 | `views::Widget`，X11 会话，Wayland 部分受限 | dmabuf 加 Dawn Vulkan | `.so` | X11 支持全部桌面形态与程序化移动；Wayland 不支持全局坐标/置顶/穿透，`move` 拒绝；托盘 D-Bus `StatusNotifierItem` |
| Android | APK：一个 Activity 加 `libclient.so` | `ui::ViewAndroid` 加 SurfaceControl | SurfaceControl 直连 Viz | `lib/<abi>/` 下的 `.so`，随 APK 分发 | 单视图；没有 `web0:window`，启动脚本用 `load` 选网址；不支持置顶/穿透/托盘/移动 |
| iOS | App 包：UIKit 外壳加 Blink，无 JIT | `UIView` | Dawn Metal | 随包签名的 framework，不支持裸 `.dylib` | 单视图；没有 `web0:window`，启动脚本用 `load` 选网址；不支持置顶/穿透/托盘/移动 |

- 单进程必须同时做两件事：命令行加 `--single-process`，并显式调 `RenderProcessHost::SetRunRendererInProcess(true)`。GPU 随之成为同进程的独立线程，不需要 `--in-process-gpu`。
- 单进程不是单线程，但多窗口共享同一渲染线程：渲染器在独立的 `Chrome_InProcRendererThread` 上，所有窗口的页面 JS 与布局共用这条渲染线程（一个窗口的死循环会阻塞其它窗口），仅 worker 各有自己的线程与 isolate。主脚本另有自己的线程与 isolate，不依赖 Blink，不和页面 JS 共用线程；V8 是渲染线程上的 Blink 初始化的，所以主脚本线程要等渲染器预热之后才起（第十节）。插件的函数在渲染线程、worker 线程或主脚本线程上被调，后台线程与 UI 线程（窗口、托盘）回到 JS 线程靠异步任务投递，重计算放 Web Worker 或 `env.spawn_blocking`。
- 退出顺序：先销毁全部 `WebContents`，再 `BrowserMainRunner::Shutdown()`，最后 `ContentMainRunner::Shutdown()`。`ShutDownInProcessRenderer()` 要求此时只剩一个渲染器 host（`./engine/src/content/browser/renderer_host/render_process_host_impl.cc:1821`）。P16 在这三步之前加了 `before_quit` 与关闭全部窗口，之后加了主脚本线程的停止，完整的五步见第十节第 6 小节。
- 自定义 scheme 走 `ContentClient::AddAdditionalSchemes`（`./engine/src/content/public/common/content_client.h:168`），content 在初始化内自动注册并锁定，页面因此持有真实 `Origin`。
- 上游把单进程定位为测试与调试模式，Chrome 与 Android WebView 的正式产品都是多进程。
- iOS 上 Blink 是上游的非默认形态：`use_blink` 默认关（`./engine/src/build/config/features.gni:41`），单进程只在 tvOS 默认打开（`./engine/src/content/app/content_main.cc:284`），iPhone 分支依附两个受授权保护的系统框架。1101 的真机探针是闸门：去掉这两个框架、无 JIT、进程内 GPU 出图、插件 framework 能加载，结论出来之前其余 iOS 卡不开工。

## 七、`patch.js` 特征自动打补丁与 AtomGit 子仓升级流程

1. 所有脚本遵守 `./skill/js.md`：`#!/usr/bin/env -S bun` 开头，禁用 `class`、`function` 与 `.then()`，用 `import.meta.dirname`、`@1-/read`、`@3-/write`、合并 `const`、列表 `_li` 后缀与数值错误码。
2. 补丁常驻，按源码特征锚点而非行号编写。每条规则声明 `file`、`anchor`（字面字符串或正则）、`expect`（期望命中次数，默认 `1`）、`op`（`OP_*` 数值常量）与载荷 `with`、`guard` 或 `from`。补丁把上游硬编码改成受 `web0_*` 参数控制，特性开关只改 `args.gn`，不重打补丁。规则登记在 `patch/lib/ruleRegistry.js` 的 `MODULE_LI`，同一文件上的规则按顺序链式套用。上游把构建图的 `visibility` 写死的地方也归补丁管：嵌入方包含了一个头文件，就得依赖得到装它的 target，`gn check` 与 `gn gen` 都认这一条；加一条放开可见性的规则（`rule/contentGn.js`，0202），客户端照常包含真头文件，不在代码里抄上游的常量。
3. 幂等状态记在 `engine/patch_state.json`：按规则保存打补丁前后的文件 SHA-256 与源码 tag，新增文件的 `before` 与删除文件的 `after` 记为 `null`。不在源码里留标记注释，格式化器会把它清掉。
4. `--check` 把每条规则判为未打、已打或漂移，整棵树必须全未打或全已打；漂移立即返回非零错误码并打印文件、锚点、实际命中次数与上下文。指纹对不上时靠补丁痕迹判定：`replace` 看 `with` 是否在文件里，`insert` 与 `wrapGuard` 看锚点旁边是否已有插入文本或条件编译行，`remove` 不留痕迹则看文件相对 git HEAD 是否有改动。`--apply` 先在内存里跑完全部规则再统一写入；`--revert` 按 `patch_state.json` 记录的路径 `git checkout` 并删除新建文件。
5. 被补丁的上游文件可以 `import("//web0/web0.gni")`，所以 `web0.gni` 只放 `declare_args`。`//base` 与 `//v8` 不能依赖 `//web0` 的头文件，这两处的 C++ 补丁由被补丁的 `BUILD.gn` 加一个预处理宏来控制（1101）。
6. 升级流水线：`script/chromiumBump.js` 查最新 Stable tag，更新 `chromium.ver`，`gclient sync`，跑 `bun patch.js --check`，修漂移规则后 `--apply`，跑通三个预设的构建与回归后合并。
7. 规则少而稳，是跟进 Chromium 的根本：能加文件就不改上游，新逻辑都放在 `embed/` 或 `OP_ADD` 加进去的文件里，上游文件只留一行钩子，钩子由 `web0_*` 参数控制；锚点钉在很少变的行上（函数签名、`#include` 列表、GN 目标的头一行），不钉在函数体中间；每条规则在 `patch/patch.test.js` 里有一段取自真实源码的夹具，升级时夹具与规则一起改，改没改对一跑便知。
8. 升级时的三件工具（1201）：`bun patch.js --check` 报漂移时给出最接近的候选行，对锚点所在的文件做相似度匹配，不只报命中 0 次；`bun patch.js --upstream-diff <旧 tag>` 只列被补丁的那些文件在两个 tag 之间的上游改动，这是升级时真正要读的东西；`bun tool/featureMatrixCheck.js` 多一步参数生效的核对，每个带 `arg_li` 的特性至少被源码树里一个 `BUILD.gn` 或 `.gni` 读取，读不到的在矩阵里标成设了白设。
9. 提交按卡切：一张卡一个提交，标题沿用 `<类型>: <摘要>`，卡号写在摘要后面的括号里；纯搬家的提交（0107）单独成一个，不混功能改动；补丁规则的提交带上夹具的更新；基线数字的提交只改 `issue/baseline_*.md`。升级 Chromium 时 `git log -- patch/rule/` 就是要复习的全部历史。

## 八、已核实的不成立假设

以下前提经对照源码核实不成立，规划不再依赖。行号对应 `engine/src` 的发行 tag `160.0.8195.35` 与 `../git` 各参考检出的当前提交。

1. `--turbolev` 默认开启且可物理剥离 Sea-of-Nodes 前端：16.1 里 `turbolev` 默认 `false`（`./engine/src/v8/src/flags/flag-definitions.h:1794`）；CSA 内建函数先建 TurboFan 图再转 Turboshaft，mksnapshot 始终带完整 TurboFan（`./engine/src/v8/BUILD.gn:6327`）。
2. `v8_enable_ecma402_icu4x` 可替代 ICU4C：只覆盖 `Intl.PluralRules`（`./engine/src/v8/gni/v8.gni:310`），Blink 自身仍需 ICU。
3. `enable_nacl`、`use_crashpad`、`blink_enable_devtools`、`enable_web_speech`、`enable_webrtc`、`v8_enable_embedded_builtins` 在 160 已不存在；`enable_spellcheck`（`./engine/src/components/spellcheck/spellcheck_build_features.gni:8`）与 `enable_devtools_frontend`（`./engine/src/content/browser/devtools/features.gni:8`）是普通赋值，`args.gn` 设不进去。
4. QUIC 没有编译开关（`./engine/src/net/BUILD.gn:814`）；BoringSSL 是 `//base` 的无条件依赖（`./engine/src/base/BUILD.gn:1669`）。
5. WebSQL、AppCache、FTP、PPAPI、NaCl 已在上游删除。
6. 图像六格式无条件编译（`./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn:18`）；Rust JPEG 是运行期特性且默认关闭。
7. 改一个参数就能剥掉 Ganesh：`skia_enable_ganesh` 与 `skia_enable_graphite` 是 DEPS 仓库 Skia 的 `declare_args`（`./engine/src/third_party/skia/gn/skia.gni:116`），src 侧不引用它们，Graphite 的 Dawn 后端由 `skia_use_dawn` 选定（`./engine/src/skia/features.gni:11`），GL 后端则是硬编码（`./engine/src/skia/features.gni:28`）。开关虽在，src 侧没有文件导入那份 `skia.gni`，写进 `args.gn` 只得到一句「Build argument has no effect」，两个后端都得走补丁；直接点名 Ganesh 类型的非测试编译单元 `//gpu` 有 61 个、`//cc` 有 21 个、Blink platform 有 5 个。
8. iOS 上 `use_blink = true` 的 content 路径按多进程写：它硬依赖 BrowserEngineKit 的多进程模型（`./engine/src/content/browser/child_process_launcher_helper_ios.mm:7`），单进程只在 tvOS 默认打开（`./engine/src/content/app/content_main.cc:284`）。
9. 单进程不是单线程：`DidCreateScriptContext` 是 `RenderFrameObserver` 的回调（`./engine/src/content/public/renderer/render_frame_observer.h:118`），跑在渲染器线程，必须投递回 UI 线程。`ContentRendererClient` 在 160 没有这个方法，worker 的挂载点是 `DidInitializeWorkerContextOnWorkerThread`（`./engine/src/content/public/renderer/content_renderer_client.h:433`）。
10. 自定义协议钩子的名字是 `CreateNonNetworkNavigationURLLoaderFactory`（`./engine/src/content/public/browser/content_browser_client.h:1851`），不是 `RegisterNonNetworkNavigationURLLoaderFactories`。
11. `use_on_device_model_service = false` 摘不掉 LiteRT：Blink platform 无条件依赖语言检测（`./engine/src/third_party/blink/renderer/platform/BUILD.gn:1860`），`content/utility` 无条件依赖端侧模型服务（`./engine/src/content/utility/BUILD.gn:62`）。
12. `enable_pdf = false` 对体积没有意义：`//pdf:pdf` 到 `//content` 没有路径，PDF 查看器是 Chrome 层的插件，`//web0` 的构建闭包里 PDFium 是 0 个目标文件。
13. `gn gen` 通过不代表参数生效：没声明的参数只得到一句警告，退出码仍是 0，而且一次只报第一个——构建脚本把这句警告拦成退出码 5，修掉一个再跑才报下一个（2515）；声明的参数也可能动不了产物，比如 `enable_trace_logging` 全仓无人读取。核对要看构建闭包。
14. `media_use_ffmpeg` 与 `media_use_symphonia` 得一起关（160 上重核）：161 曾以 `media_options.gni:213` 的断言要求 ffmpeg 依赖 Symphonia 解码器，160 已删该断言，`media_use_symphonia_decoder = media_use_symphonia` 只是普通赋值（`./engine/src/media/media_options.gni:146`）；两个参数一起关现在是 `media-audio` 的设计选择，不再有断言约束。
15. `wasm` 不能只靠参数关：`v8_enable_webassembly = false` 之后 V8 不编译 WebAssembly 的 JS 胶水（`./engine/src/v8/BUILD.gn:7103` 在开关之内），Blink 的脚本流式加载器却无条件引用 `v8::WasmModuleCompilation`（`./engine/src/third_party/blink/renderer/bindings/core/v8/script_streamer.cc:1880`），链接报未定义符号（2026-12-08 实测）。
16. V8 快速调用的旧资料不适用于本版：`FastApiCallbackOptions` 没有 `fallback`（`./engine/src/v8/include/v8-fast-api-calls.h:461`）；TypedArray 与 ArrayBuffer 不再直接支持（`./engine/src/v8/include/v8-fast-api-calls.h:223`）；返回值不能是 JS 对象（`./engine/src/v8/include/v8-fast-api-calls.h:514`），因此 `async fn`（返回 Promise）不能走快速路径；Maglev 不支持快速调用。另外在 Turboshaft 降级路径（`./engine/src/v8/src/compiler/turboshaft/fast-api-call-lowering-reducer.h:120`）中，参数类型不符在进入 C 函数前就回退慢路径，而一旦进入快速入口并抛出异常则直接 `PropagateException`，**不再回退调用慢路径**，不存在副作用执行两次的风险。
17. `v8::External` 没有终结器（`./engine/src/v8/include/v8-external.h:52`），不能拿它承载 Rust 数据的寿命；跨语言回调防环靠 `v8::Private`（`./engine/src/v8/include/v8-object.h:49`）挂回 JS 对象私有槽，外部内存压力靠 `v8::ExternalMemoryAccounter`（`./engine/src/v8/include/v8-external-memory-accounter.h:38`）。
18. iOS 上不开 JIT 是用自己内核的必要条件，不是全部：`//content` 与 V8 在 iPhoneOS 上链接 BrowserEngineKit（`./engine/src/content/browser/BUILD.gn:2852`、`./engine/src/v8/BUILD.gn:5985`），视图基类、文本输入、按键、上屏与消息泵都依附它，去掉它们要补丁（1101）。部署目标只决定 V8 的代码页写保护是否编入（`./engine/src/v8/src/base/build_config.h:46`），与这几个框架无关。
19. `websocket` 也不能只靠参数关：`enable_websockets = false` 之后 `//net` 不再编译 `server/` 下的 HTTP 服务端（`./engine/src/net/BUILD.gn:1898` 在开关之内），`//content` 无条件编入的 DevTools HTTP 处理器（`./engine/src/content/browser/BUILD.gn:816`）却整个建立在 `net::HttpServer` 上，链接时这一族的 19 个符号全部未定义（2026-12-08 实测）。`devtools` 特性只裁前端资源（0606），解不开这条依赖。
20. 构建工具不能混用：`third_party/depot_tools/ninja` 是包装脚本，找不到树内的 CIPD 版就回退到 PATH 上的 ninja。Homebrew 版 1.13.2 写的 `.ninja_log` 是 v7，树内 `third_party/ninja/ninja` 1.12.1 写的是 v6，日志版本对不上时新版本把旧日志整个丢弃，每个目标都查不到命令行记录，一次增量构建变成 41395 步的全量重编（2026-12-08 实测）。构建命令固定用 `engine/src/third_party/ninja/ninja`。
21. `bun test` 不能带目录过滤：位置参数是子串匹配，源码树同步之后 `script/`、`tool/`、`patch/` 会扫进 Chromium 自带的测试文件，一次多出 71 个假失败。测试入口只有 `./test.sh`，它带 `--path-ignore-patterns='engine/**'`。
22. 单可执行文件的入口不能照抄 content_shell 的 `EarlyMallocZoneRegistration()`：PartitionAlloc 自带 `__attribute__((constructor(0)))`（`./engine/src/base/allocator/partition_allocator/src/partition_alloc/shim/allocator_shim_override_apple_default_zone.h:283`），静态初始化时已是默认 malloc zone，`main()` 里再调会报 "The PartitionAlloc default zone has unexpectedly already been registered." 并中止（2026-12-08 实测）。content_shell 与 Chrome 调它，是因为它们的入口是极小启动器，引擎在之后加载的框架里。
23. official 构建里 `CHECK` 不留一个字：`CHECK_WILL_STREAM()` 为 false（`./engine/src/base/check.h:253`），条件串与消息都被剥掉，只剩一个 `SIGTRAP`（2026-12-08 实测，缺 pak 的客户端无输出退出）。要让人看懂启动失败用 `LOG(FATAL)`，日志还没起来的地方用 `fputs` 加 `abort()`。
24. macOS 上 ICU 数据与 V8 快照只在 bundle 的 `Contents/Resources/` 里找（`./engine/src/base/i18n/icu_util.cc:180`、`./engine/src/gin/v8_initializer.cc:165`），没有 `DIR_EXE` 回退。客户端必须是 app bundle，三个文件缺一个都起不来：缺 pak 或 ICU 数据立即中止；缺快照时每个子进程一起来就死，网络服务陷入重启循环（2026-12-08 实测）。
25. `//content` 不替嵌入方引导子进程的沙箱：被沙箱的子进程必须在 `ContentMain` 之前自己跑完 `SeatbeltExecServer`，否则过不了 `./engine/src/content/app/content_main_runner_impl.cc:1117` 的检查。Chrome 靠预先注入的 aperitif，content_shell 靠入口里的一小段，`//web0` 的 `main()` 照后一种写。
26. 关掉一个特性会不会改变产物，取决于它带不带上游参数。81 个特性里：Tier A 25 个，19 个带 `arg_li`、6 个没有（`software-gpu`、`pdf`、`printing`、`dbus`、`udev`、`gio`）；Tier B 39 个，只有 `media-audio`、`media-video`、`built-in-ai` 带参数，其余 36 个只有补丁模块；Tier C 7 个全是补丁。`web0_*` 目前只写进 buildflag 头文件，没有任何上游文件读它。所以 `preset-full,jit` 的 146 MB 基本等于上游 `//content` 的默认闭包，裁剪的实绩要等补丁落地（2026-12-08 实测，见 `issue/baseline_mac.md` 的体积归因）。
27. 产物构成（2026-12-08，重链加 `-Wl,-map` 按符号归因）：`__text` 129.1 MB、`__const` 11.4 MB、`__cstring` 4.0 MB，其余 2.4 MB。命名空间上 `blink` 34.9、`v8` 16.7、`content` 7.4、`std` 3.6、`net` 3.4、`webrtc` 3.3、`base` 2.6、`mojo` 2.3、`tint` 2.1，剩下 51.8 MB 是 C 库与匿名命名空间的长尾。ThinLTO 抹掉了按目标文件的归属，只能按符号名。
28. SwiftShader 的 1182 个目标文件（146.8 MB）在链接后全部被 `-dead_strip` 掉，存活符号为 0：`enable_swiftshader = false` 省的是构建时间与磁盘，不是产物体积。同理，`//content` 里 Chrome 专属组件的对象文件很大（`optimization_guide` 19.2 MB、`litert` 19.2 MB），存活下来的只有 2.2 MB 与 0.1 MB。
29. 零补丁能设、但还没设的参数（2026-12-08 逐条在本构建上跑 `gn gen`）：`include_transport_security_state_preload_list = false`（HSTS 预载表 0.75 MB）、`produce_v8_compile_hints = false`（Electron 也关，没有 UKM 后端时它只让首屏变慢）、`generate_about_credits = false`（只省构建时间，许可清单由打包环节给）。同一次实验里被拒的：`enable_swiftshader`、`safe_browsing_mode`、`enable_pdf`、`enable_printing`、`enable_extensions` 被根构建图锁住（等 0201 的 `patch/rule/buildMount.js`）；`enable_perfetto_trace_processor = false` 撞 Perfetto 自己的断言（`./engine/src/third_party/perfetto/src/trace_processor/BUILD.gn:23`）；`enable_resource_allowlist_generation = true` 撞工具链断言（`./engine/src/build/toolchain/gcc_toolchain.gni:46`，Electron 用一条补丁放开 macOS 与 Linux，再按实际引用重打 pak）。
30. `gn gen` 读整棵树的 BUILD.gn，与根目标无关：本树 5,031 个文件、37,511 个目标，加不加 `--root-target=//web0:web0` 都是这个数（2026-12-08 实测）。所以 chrome/ 里那些 `assert()` 无论根分组依赖什么都照旧执行，`patch/rule/buildMount.js` 只是把根分组清空、让 `ninja` 默认不再编测试，并不能把被断言的开关放出来。`enable_pdf`、`enable_printing`、`enable_extensions`、`safe_browsing_mode`、`enable_swiftshader` 要关，必须在断言处打补丁，不靠窄图；`enable_resource_allowlist_generation` 同理。

## 九、能力归类

第四节只列可选特性，它的三条判定同样给出几个去处。不在这里的能力属于核心，始终编入。

桌面平台上 `gn gen` 会求值根 `BUILD.gn` 带出的全部目标，其中有无条件依赖的 Chrome 目标。它们文件开头的 `assert()` 和「只有开关开着才存在」的依赖，把一批开关锁在了上游默认值上：这些开关本身是 `declare_args`，却不能从 `args.gn` 关掉。下面两行「被根构建图锁住」说的都是这件事，逐个用真实 `gn gen` 试过（2026-12-08，macOS）。

| 去处 | 能力 | 依据 |
|---|---|---|
| 永久关闭，参数可关 | media remoting、GWP-ASan、paint preview、cppgc 对象名、内存协调调试页、harfrust 的 gfx 接入、IAMF、校验型命令解码器；macOS 上的 ANGLE 的 GL 与 Vulkan 后端、Dawn 的 SwiftShader、Tint 的 GLSL 与 HLSL 写出端 | 客户端无从上报或用不上，macOS 只走 Metal，`script/lib/baseGn.js` 写进基线 |
| 永久关闭，被根构建图锁住 | extensions、supervised users、Safe Browsing 的 0 档 | `chrome/common/BUILD.gn` 与 `chrome/test/BUILD.gn` 断言前两个（`./engine/src/chrome/common/BUILD.gn:327`、`./engine/src/chrome/test/BUILD.gn:71`），下载与反馈目标依赖只在 1、2 档存在的 Safe Browsing 目标；要关先打补丁 |
| 可选特性，桌面上被根构建图锁住 | `pdf`、`printing`、`software-gpu` | `chrome/browser/pdf/BUILD.gn:9` 断言 `enable_pdf`，打印预览断言 `enable_print_preview`（`./engine/src/chrome/browser/ui/webui/print_preview/BUILD.gn:11`），`content_shell_swiftshader_binaries` 依赖只在开着时存在的 `//ui/gl:swiftshader_vk_library_copy`；Android 与 iOS 上游本来就关着。`pdf` 另有一层：PDF 查看器是 Chrome 层的插件，`//content` 根本不链接 PDFium，特性开启要做的是客户端自己接上查看器 |
| 永久关闭，需补丁剔除 | Payment Request、FedCM、WebSMS、数字证件、optimization guide 挂钩、Skottie | 前五项依赖账号、支付或短信基础设施，客户端无从实现，0609；Skottie 只服务界面动画，0606 |
| 永久关闭，需补丁剔除 | 遥测与实验框架（field trial 同步、UMA 与 UKM）、账号体系（Google API 客户端、GCM、sync、signin、policy）、optimization guide 与 update_client、追踪服务 | 都没有开关，经 `content/browser`、`services/network` 与 Blink 的公开头进闭包；0610、0611、0706 |
| 零补丁摘不掉，等补丁 | LiteRT 与 xnnpack、libwebrtc、libvpx、Perfetto 客户端库 | Blink platform 无条件依赖语言检测（`./engine/src/third_party/blink/renderer/platform/BUILD.gn:1860`），`content/utility` 无条件依赖端侧模型服务（`./engine/src/content/utility/BUILD.gn:62`），`use_on_device_model_service` 管不到它，门槛是 `use_blink`（`./engine/src/services/on_device_model/BUILD.gn:26`）；WebRTC 与 libvpx 经 Blink 的 peerconnection 与 mediarecorder 模块进来；`libperfetto` 是 `//base` 的无条件依赖（`./engine/src/base/BUILD.gn:2624`） |
| 永久关闭，不进规划 | Widevine 与 PlayReady 等 DRM | 需要商业授权；`enable_library_cdms` 在桌面默认开着，又被 `media/cdm/library_cdm/cdm_paths.gni:8` 的断言锁住 |
| 跟随所属特性 | Media Source 随 `media-video`，WebTransport 随 `http3-quic`，OpenH264 随 `webrtc`，HEVC、杜比视界与环绕声直通随 `media-proprietary`，Screen AI 随 `accessibility` | 没有所属特性就没有意义 |
| 跟随上游平台条件 | NFC、智能卡、通讯录选择、直接套接字、本地字体访问、Web Share、画中画、PWA 安装 | 只在个别平台存在或体量很小；应用需要时再由新卡提成特性 |
| 设了无效 | Skia 自带的开关（`skia_enable_ganesh`、`skia_use_xps` 等）、`use_browser_spellchecker` | 在这个构建里不是 `declare_args`，`gn args --list` 查不到，写进 `args.gn` 只得到一句「Build argument has no effect」 |
| 设了白设 | `enable_trace_logging`、`enable_harfrust`、`skia_enable_skshaper`、`libyuv_use_absl_flags`、只属于 Chrome 层的 `enable_message_center` 与 `enable_browser_speech_service` | 参数是声明的，单独叠上去之后两个目标的构建闭包与命令行都没有变化 |
| 设了编不过 | Chrome 级回声消除、点对点端口、`websocket` | `chrome_wide_echo_cancellation_supported = false` 连带关掉 `SYSTEM_LOOPBACK_AS_AEC_REFERENCE`，`./engine/src/media/audio/mac/audio_manager_mac.cc:62` 在保护之外读它；`is_p2p_enabled = false` 之后网络服务不再生成 `p2p.mojom-blink.h`，Blink platform 的 `socket_dispatcher.h:36` 却无条件包含它。两者都通过 `gn gen`，到编译才失败。`enable_websockets = false` 也通过 `gn gen`，到链接才失败，补丁归 0403 |

31. `file://` 页面加载不了 ES 模块：`file://` 的源是 null，`<script type="module" src="./main.js">` 与 `import './x.js'` 一律被 CORS 拦下，控制台报 "Cross origin requests are only supported for protocol schemes: http, …"（2026-12-08 用 Chrome 158 的 headless 实测，页面空白）。所以 0203 的 `file://` 加载只保证单文件页面与不带 `type="module"` 的脚本；多文件的应用走 0205 的 `app://`。要让 `file://` 也能用模块，得由客户端给页面打开 `allow_file_access_from_file_urls`（Electron 的做法），代价是页面能 `fetch` 别的本地文件，默认不开。
32. 应用启动时进程里的 V8 还没初始化：`gin::V8Initializer::Initialize` 是进程级的一次性守卫（`./engine/src/gin/v8_initializer.cc:563`），单进程下它由渲染线程上的 Blink 调用，而渲染线程要到第一个 `RenderProcessHostImpl` 启动时才创建（`./engine/src/content/browser/renderer_host/render_process_host_impl.cc:2074`）。没有窗口就没有 V8，主脚本的 isolate 必须排在渲染器预热之后；客户端也不能抢先初始化，那样 Blink 随后设的 V8 标志会被整段跳过。`RenderProcessHostObserver::RenderProcessReady` 只说明通道起来了，不保证 Blink 已经调用 V8 初始化：2026-12-10 实测在它之后立刻建 `kUtility` isolate 会间歇 SIGTRAP。预热因此再等 `gin::IsolateHolder::Initialized()` 为真，每 5 毫秒看一次。Chromium 自己有不经 Blink 的 isolate：`gin::IsolateHolder::IsolateType::kUtility` 是 PDFium 与 ProxyResolver 用的（`./engine/src/gin/public/isolate_holder.h:68`），主脚本照这一种建。树里没有现成的裸 isolate 模块运行器（`gin/modules/` 只有 `console`），ES 模块加载要对着 `v8::Module` 自己写（`./engine/src/v8/include/v8-script.h:187`）。
33. macOS 上没有「`views::Widget` 承载页面」这条路可抄：content_shell 的 mac 平台委托用的是裸 `NSWindow` 加页面的原生视图（`./engine/src/content/shell/browser/shell_platform_delegate_mac.mm:132`、`:222`），`views::Widget` 只在 Linux 与 Windows 的委托里（`./engine/src/content/shell/browser/shell_platform_delegate_views.cc:373`）。这个构建在 macOS 上没有 Aura，`gfx::NativeView` 是 NSView 的包装（`./engine/src/ui/gfx/native_ui_types.h:139`），`WebContentsViewMac` 也不是 `views::View`，只带一个给 Views 宿主用的接口（`./engine/src/content/browser/web_contents/web_contents_view_mac.h:52`）。要走 Views 得挂 `views::NativeViewHost`，并把 `//ui/views` 拉进链接，而 `//web0:web0` 的依赖闭包里现在没有一个 `ui/views` 的目标（12026 个目标，2026-12-09 用 `gn desc` 核实）。所以 macOS 的窗口宿主是 `NSWindow`，形态开关落到 style mask、`setOpaque:`、`setLevel:` 与 `setIgnoresMouseEvents:`；无边框窗口的边缘缩放 AppKit 不自带，要自己做，或者到时候量过体积差再引入 Views（1304）。

34. JS 对话框不需要嵌入方的面板：`WebContentsDelegate::ShouldSuppressDialogs` 回真时 `//content` 自己回答，不等嵌入方，DevTools 的处理器在场也一样（`./engine/src/content/browser/web_contents/web_contents_impl.cc:9922`、`:9961`）；离开确认在同一条路上直接放行（`./engine/src/content/browser/web_contents/web_contents_impl.cc:10070`）。于是客户端没有 `JavaScriptDialogManager`：`alert` 立即返回，`confirm` 得 `false`，`prompt` 得 `null`（2026-12-09 端到端实测：可信点击之后页面在 5 毫秒内拿到三个结果，带用户手势的离开没有面板）。
35. 右键菜单、文件选择、剪贴板都不需要嵌入方写平台代码。不实现 `GetWebContentsViewDelegate`，右键就没有菜单，页面自己的 `contextmenu` 处理器照常生效（`./engine/src/content/public/browser/web_contents_view_delegate.h:60`，2026-12-09 端到端实测）。`ui::SelectFileDialog` 五个平台各有实现（`./engine/src/ui/shell_dialogs/select_file_dialog_mac.mm:30`、`./engine/src/ui/shell_dialogs/select_file_dialog_win.cc:206`、`./engine/src/ui/shell_dialogs/select_file_dialog_linux_portal.cc:92`、`./engine/src/ui/shell_dialogs/select_file_dialog_android.cc:60`、`./engine/src/ui/shell_dialogs/select_file_dialog_ios.mm:113`）。Electron 也是这么做的：默认没有右键菜单，对话框只往 JS 发事件、`prompt` 不支持、离开确认直接放行，查找只有 JS 接口，文件选择复用 `ui::SelectFileDialog`（2026-12-09 对照 Electron 的浅克隆核实）。它把 245 个 `chrome/browser` 源文件编进自己，另在 114 个文件里混写平台的条件编译，这两点不学。
36. 界面代码写不成树内 Rust：GN 构建里的 Rust 只能依赖 `engine/src/third_party/rust/` 里已有的 crate（约 300 个，引入新 crate 走 `./engine/src/third_party/rust/README-importing-new-crates.md:1` 的流程），那里有 `cxx`、`libc`、`windows-sys`，没有 `objc2`、`jni`、`gtk`（2026-12-09 列目录核实）。AppKit、Android 的 Java 界面与 GTK 的调用留在 C++、ObjC 与 Java。要把窗口层也写成 Rust，得换成 cargo 链接预构建引擎库的形态，那时 `cfg` 才是主机制。
37. 页面能自己算拖拽，不需要平台的可拖拽区域：PointerEvent 的 `screenX` / `screenY` 是相对屏幕的 CSS 像素，`clientX` / `clientY` 是相对内容区左上角的 CSS 像素，两者相减就是内容区原点在屏幕上的位置。窗口被移动之后，下一次事件的这两个值给的是新位置，所以 `screen - 按下时的 client` 得到的绝对位置自校正，不累积 IPC 的滞后误差。按下时 `setPointerCapture` 保证指针离开元素后事件仍回到该元素；指针短暂跑到窗口外时事件会停，等窗口跟上后继续，这是已知代价。绝对定位在 Wayland 上不可用（客户端不能设顶层窗口位置），macOS、Windows、X11 可用。2026-12-09 定为默认实现；Wayland 不能设绝对位置，那里用 `drag(win)` 调原生 `xdg_toplevel.move` 回退。`-webkit-app-region` 与 `DraggableRegionsChanged` 不进设计。
38. 权限的规则来源在启动脚本，不在配置文件，也不在另一份清单。Electron 的做法是每个 session 一个 `setPermissionRequestHandler` 回调，请求来了再问应用；那要求每一次权限请求都跨线程回到应用的 JS，回调不在时页面挂起。这里把规则在第一个窗口之前一次写好、编译成只读表，权限请求在 UI 线程上直接答，不回调 JS，也不弹提示。规则在启动脚本里与建窗写在一起，改权限不用改第二份文件，也不重新打包。
39. 移动端的窗口接口没有意义：Android 是一个 Activity、iOS 是一个 `UIViewController`，系统不给应用设顶层视图的绝对位置，也没有多窗口。启动脚本在移动端只做两件事：`allow` 声明权限，`load(url)` 决定唯一的视图加载什么。`web0:window` 在移动端不可导入，`win:*` 一项都不授予。

`gn gen` 每次只报第一个无效参数，退出码仍是 0；构建脚本读 `gn gen` 的输出，把这句警告变成退出码 5，修掉一个再跑才报下一个（2515）。

## 十、应用模型：主脚本、模块导入、能力与线程

这一节回答四个问题：应用怎么启动，窗口函数怎么到 JS 手里，谁有权做什么，单进程里这些代码各跑在哪条线程上。对应的卡在 P16 与 P13：运行时 1601、能力模型 1602、内置模块与 ESM 导入 1603、启动与生命周期 1604、性能 1605、窗口管理器 1301、宿主服务 1302、`web0:window` 1303。

权限、初始窗口的形态、应用名与插件清单都在启动脚本里设置，没有别的配置文件：入口 JS 所在目录就是站点 `app://localhost/` 的根，启动脚本 `import { name, loadPlugin, allow } from 'web0:app'` 与 `import { open } from 'web0:window'`，调 `name` 设应用名、`loadPlugin` 声明要加载的原生插件、`allow(origin, name_li)` 声明来源能有什么权限与能导入哪些模块，调 `open(opts)` 建初始窗口并指定透明、无边框、置顶这些形态；移动端没有窗口接口，由启动脚本调 `load(url)` 决定唯一的视图加载什么。拖拽完全在页面里用 pointer 事件加 `move` 实现，不再使用 `-webkit-app-region` 与各平台的可拖拽区域。

### 1. 线程

| 线程 | 上面跑什么 | 不跑什么 |
|---|---|---|
| UI 线程 | 窗口管理器、原生窗口、`WebContents` 的浏览器一侧、托盘、策略判定 | 应用与页面的 JS |
| 进程内渲染线程 | Blink 的 isolate：所有窗口的 DOM、布局与页面 JS | 主脚本 |
| Worker 线程 | 各自的 isolate 与脚本 | |
| 主脚本线程 `Web0Host` | 主脚本的 isolate：应用逻辑、建窗、生命周期 | DOM、页面的 JS |
| IO 线程、GPU 线程、线程池 | 网络、合成、Rust 的 `spawn_blocking`、V8 的后台任务 | 任何应用的 JS |

规则五条：

1. 原生窗口与 `WebContents` 只在 UI 线程上碰。
2. 应用代码不上 UI 线程，页面 JS 与主脚本不共用线程。
3. 没有一条 JS 线程阻塞另一条。跨线程的调用全是异步往返，结果靠唤醒回到原线程（0306、1302）；同步的只有纯数据，即 `cap`（随模块导出的冻结快照对象）、常量与句柄。
4. 一条 JS 线程卡住，不拖住 UI 与主脚本。页面的死循环仍然会拖住别的窗口，这是单进程共享渲染线程的既定代价，出口是 Worker 与 `spawn_blocking`。
5. 跨线程只传值，没有不带序列检查的共享可变状态。

V8 由渲染线程上的 Blink 初始化，应用启动时进程里还没有 V8（第八节第 32 条）。所以启动先预热渲染器，就绪之后才起主脚本线程。

### 2. 启动

1. 读入口（第一个位置参数），注册 scheme（`app://`、`web0:`），在 content 初始化之前。
2. 发起渲染器的预热，不等它。
3. 建窗口管理器与平台能力表。插件动态库由启动脚本的 `loadPlugin` 在第一次建窗之前加载，每个进程一次；内置模块随客户端发布。
4. 渲染器就绪、并且 V8 已初始化之后，起主脚本线程、建 isolate、装内置模块。
5. 跑入口：有位置参数就用第一个当启动脚本，没有就用工作目录或可执行文件旁的 `main.js`，都没有就报错；入口之后的参数交给 `arg_li`。窗口由脚本调 `open` 建（1607）。

第 3 步在第 2 步发起之后立刻做，与渲染器的初始化并行，不等它。`--test` 也接受一个启动脚本，走完整的启动流程。

启动脚本在建立第一个窗口之前先调 `allow` 声明策略。策略表在第一个窗口（移动端是第一次 `load`）建立时冻结；之后再调 `allow` 抛 `StateError`。没有 `allow` 调用时只有一条隐式规则：应用自己的来源 `app://localhost` 允许 `plugin:*`，所以应用页面默认能导入随包插件、拿不到任何浏览器权限。应用要摄像头、地理定位或别的来源，就在启动脚本里显式写一行。

### 3. 内置模块与 ESM 导入

| 上下文 | 线程 | 得到什么 |
|---|---|---|
| 主脚本 | 主脚本线程 | `import` 全部内置模块与启动脚本声明的全部插件，全部能力；`allow` 只在这里 |
| 白名单来源的主 world（页面与 worker） | 渲染线程、worker 线程 | 按这个窗口被授予的能力裁剪的 `web0:window`、`web0:app` 与插件模块；移动端没有 `window` |
| 白名单外的来源、没被授予该模块的来源、跨源子 frame、隔离 world | | `web0:` 的加载请求被拒绝 |

- 没有全局 `web0`，也不往 `globalThis` 或 `window` 上挂命名空间；`typeof web0` 是 `undefined`。
- 启动脚本与页面都写 `import { open } from 'web0:window'`、`import { allow } from 'web0:app'`；动态 `import('web0:<模块>')` 拿到同一个命名空间。
- 内置模块 `window` 与 `app` 是保留名，不用配置。`open` 这类函数只在被授予时出现在命名空间里。
- `window` 只在桌面平台提供。移动端没有多窗口、没有移动，启动脚本用 `load(url)` 决定唯一的视图加载什么；移动端导入 `web0:window` 失败。
- 页面默认有 `win:read` 与 `win:write`，拖拽用 pointer 事件加 `move`，不用任何配置。
- `web0:window` 的 `on(kinds, cb, win?)`：`kinds` 是一个事件名或名字数组，`win` 省略时是自己窗口，返回订阅号，`off(id)` 退订。

### 4. 能力与窗口类别

网页权限与模块导入由策略表判定，不逐项写委托（0206）。表由启动脚本的 `allow(origin, name_li)` 逐条建立，第一次建窗之前编译好并冻结，判定在 Rust 的 `web0_policy` 里做，权限委托、媒体入口与 `web0:` 的导入检查都问它。不弹提示，也不保存选择。没有第二份配置文件写这一项。

- 规则只写允许：一条规则是一个来源模式加一份名字清单。一次请求的来源匹配上哪些规则，就取这些规则允许的名字的并集；不在并集里的一律拒绝。
- `allow` 只给启动脚本：它跑在主脚本线程上，一次调用只改规则表；编译好的策略对所有线程只读。规则写错时 `allow` 当场抛错，错误指向调用它的那一行。
- 来源模式：`*` 任意；`https://example.com` 精确，端口省略即协议的默认端口；`*.example.com` 是任意层级的子域，不含根域；协议与端口都可以写 `*`。主机不分大小写。不透明的来源（`data:`、沙箱、`blob:null`）永远不匹配。
- 名字是封闭的词表，写错在 `allow` 里就报错。网页权限用 Permissions API 的名字（`geolocation`、`camera`、`microphone`、`notifications`、`midi`、`clipboard-read`、`clipboard-write` 等），与 `blink::PermissionType` 的枚举值一一对应；`*` 是全部。
- 导入二进制模块写成 `plugin:<模块名>` 或 `plugin:*`。它与 `plugin_li` 是两层：`plugin_li` 决定进程加载哪些模块，是上限；规则决定哪个来源能导入已加载的模块。`app://localhost` 有一条隐式规则只给 `plugin:*`。
- 有规则的来源就是可信来源，可以进应用窗口（无边框、透明、置顶、穿透）。只给来源窗口、不给权限的写法是 `allow(origin, [])`。`app://localhost` 永远可信。
- 判定看发起请求的 frame 或 worker 自己的来源，顶层页被允许不带动它的跨源 iframe。fenced frame 一律拒绝。
- 应用窗口的白名单就是策略表里有规则的来源；不再有单独的 `origin_li`。
- `win:*` 这些能力不进策略表：它们由启动脚本在开窗口时按窗口授予。两边的匹配器共用。

| 能力 | 允许的操作 |
|---|---|
| `win:read` | 读自己窗口的边界、状态、标题、缩放比与平台能力表 |
| `win:write` | 改自己窗口的边界、标题与显隐，移动、最小化、最大化、还原、聚焦、关闭自己 |
| `win:shape` | 改自己窗口的形态：无边框、透明、置顶、鼠标穿透、不进任务栏 |
| `win:create` | 创建窗口；给新窗口的能力必须是自己能力的子集。操作它另需 `win:others` |
| `win:others` | 按句柄操作别的窗口 |
| `msg:host` | 与主脚本互发消息 |
| `app:lifecycle` | 保活与结束进程；生命周期事件只发给主脚本 |

- 身份由宿主从上下文里取，JS 伪造不了。放行与否在宿主服务里判，不在 JS 里判。
- 默认拒绝：主脚本拥有全部，应用页面默认得到 `win:read` 与 `win:write`，`cap_li` 写的是完整集合。
- 窗口分两类。应用窗口只加载白名单里的来源，白名单就是策略表里有规则的来源，应用窗口可以有特权形态；网页窗口加载任意网址，强制普通形态，页面能力为空。远程内容进不了透明或置顶的窗口。
- 应用窗口的顶层导航要离开白名单来源时，默认取消并交给系统浏览器。
- `window.open` 与 `target=_blank`：http(s) 交给系统浏览器，其余拒绝；启动脚本可以用 `web0:app` 的 `on("new_window", cb)` 接管。没有 `new_window` 配置项，页面不能靠一个布尔开关打开新窗口。
- `win:create` 只管创建，操作创建出来的窗口要 `win:others`。生命周期事件只发给主脚本。
- 移动端没有窗口能力：`win:*` 一项都不授予，`web0:window` 不存在，只有 `load` 换唯一的视图加载的网址。
- 拒绝统一是 `name` 为 `NotAllowed` 的 `Error`。

### 5. 窗口形态与拖拽

预设是 `MODE_NORMAL`、`MODE_FRAMELESS`、`MODE_TRANSPARENT`、`MODE_TOOL`、`MODE_PET` 与 `MODE_FULLSCREEN`，再加正交的布尔开关 `decorated`、`transparent`、`on_top`、`skip_taskbar`、`resizable`、`focusable`、`accept_events` 与 `forward_mouse`。启动脚本把它要的形态写进 `open(opts)`，初始窗口就是那个形态。平台不支持就拒绝并说明原因，不降级。窗口类别与导航去向也是封闭的枚举，同样是数值常量：`TRUST_APP`、`TRUST_WEB`、`NAV_EXTERNAL`、`NAV_DENY`、`NAV_ALLOW`。

拖拽不使用 `-webkit-app-region`，也不让平台算可拖拽区域：页面用 pointer 事件自己算，宿主提供 `move(x, y, win?)`，`win` 省略时是自己窗口；Wayland 上换成 `drag(win)`，由原生启动一次系统移动。

1. 坐标是**内容区左上角在屏幕上的位置**，单位是 CSS 像素，与 PointerEvent 的 `screenX`、`screenY` 同一个坐标系。页面按下时记 `grab_x = event.clientX`、`grab_y = event.clientY`，移动时算 `x = event.screenX - grab_x`、`y = event.screenY - grab_y` 交给 `move`。`clientX` 从内容区左上角量起，所以减掉它得到的就是内容区原点；窗口在移动也没关系，下一次事件的 `screenX` 与 `clientX` 给的是新位置，公式自校正，不会累计漂移。
2. 按下时 `setPointerCapture`，`pointerup`、`pointercancel`、`lostpointercapture` 都结束这次手势；拖拽手柄上写 `touch-action: none` 与 `user-select: none`。窗口跟着指针走，指针一直在窗口里；IPC 的滞后让指针短暂跑到窗口外时事件会停一下，恢复后继续，这是这套做法的已知代价。
3. `move` 是异步的：JS 线程发请求，UI 线程改原生窗口。页面在 `pointermove` 里直接调用，不 `await`；宿主对同一个窗口的移动写入只留最后一条，UI 线程每次只做一次 `setFrame`。返回的 Promise 只用来观察失败（例如平台不支持绝对定位）。
4. 平台事实：macOS、Windows、X11 能设窗口的绝对位置；Wayland 的客户端不能设顶层窗口的位置，`move` 在那里拒绝并说明原因，能力表里 `move` 为假。移动端没有这个接口。
5. 无边框窗口的边缘缩放不在这一套里：`move` 只管移动。缩放走 `boundsSet(opts, win?)` 或平台自带的边，等有应用需要时再单独立卡。
6. **透明不等于透传。** 透明背景只改变合成，窗口的矩形仍然接收鼠标；页面里给元素写 `pointer-events: none` 也不会让点击穿到下面的窗口。要透传用 `shapeSet(opts, win?)` 的 `accept_events: false`，`open(opts)` 也收同一个开关；没有单独的透传函数。平台落地：macOS 是 `setIgnoresMouseEvents:`，Windows 是 `WS_EX_TRANSPARENT | WS_EX_LAYERED`，Linux 是 X11 的输入形状与 Wayland 的 `wl_surface` input region。`accept_events: false` 时窗口收不到任何鼠标事件，键盘照常。
   `forward_mouse: true` 让页面在透传期间仍收到 `mousemove`（macOS 的 `setAcceptsMouseMovedEvents:`；Windows 要一个低级的鼠标钩子，第一版不做；Linux 没有）。应用用它自己的 JS 判断指针是否回到不透明的像素或元素上，再关掉透传。**不做逐像素的 alpha 命中测试**：Electron 与 Tauri 也不做，它们同样把 `setIgnoreMouseEvents` / `set_ignore_cursor_events` 交给应用，由应用配 `forward` 自己算。
7. **`-webkit-app-region` 不进设计。** 它只做原生拖拽，不做透传：落在 `drag` 区域里的点击启动窗口移动，不是穿到下面的窗口。接它要 `SetSupportsDraggableRegions`、`DraggableRegionsChanged`，再由每个平台把区域变成命中测试；macOS 上还要 `views` 的 frame view，而本客户端在 macOS 上没有 Aura 与 `//ui/views`（第八节第 33 条）。Wayland 不能设顶层窗口的绝对位置，`move` 在那里不可用；那里用 `drag(win)` 调原生的 `xdg_toplevel.move` 作为回退，能力表里 `move` 为假、`drag` 为真。其它平台不需要 `drag`，pointer 事件加 `move` 就够。

### 6. 生命周期

- 窗口数归零时发 `window_all_closed`。没有保活来源就进退出流程，有就继续。保活来源是托盘里的图标，或主脚本调过的 `keepAlive(true)`；没有 `keep_alive` 配置项。托盘要通知客户端「有图标在场」，还缺一个宿主表入口：按 1302 的版本化规则追加是 1307 的建议，属用户拍板事项，拍板前不写进 ABI。
- 退出顺序：`before_quit`（最多等 2 秒），关闭全部窗口，销毁全部 `WebContents`，停主脚本线程并释放 isolate，`BrowserMainRunner::Shutdown()`，最后 `ContentMainRunner::Shutdown()`。
- 页面无响应时发 `unresponsive` 给主脚本，由主脚本决定关不关。生命周期事件都只发给主脚本，页面被授予 `app:lifecycle` 也一样。

### 7. 安全边界

这套模型拦的是网页来源的 JS 对窗口与应用能力的误用。单进程没有沙箱，渲染器被攻破就是整个进程被攻破，这一点和任何单进程浏览器相同。插件是完全信任的原生代码。远程调试端口是完全特权通道，只在 `devtools` 构建里认，并且只绑回环。网页窗口的主 frame 导航到 `app://localhost` 要不要按离开应用来源拦下（跨源 iframe 的 frame 与子资源加载已由来源检查拦住），是安全姿态收紧，待用户拍板（1307 第 27 条 (a)）；拍板前维持放行。

### 8. 性能规则

1. 拖拽由页面 pointer 事件驱动 `move`；宿主对同一个窗口的移动写入只留最后一条，UI 线程每次手势只做一次 `setFrame`，不在 UI 线程跑任何页面代码。
2. 带可覆盖状态的事件边沿触发：每个窗口每个状态通道至多一条在途，带最新值。顺序类事件不合并，也不丢。
3. 排队中的边界写入只留最后一条。
4. 批量接口 `set(win, opts)`，一次往返改多项。
5. 同步只给纯数据，其余一律异步。
6. 应用代码不上 UI 线程，`env.run_on_ui` 的闭包限时。
7. 注入不访问不绑定。

数字由 1605 量出来，记进 1202 的基准。

### 9. 没选的做法

- 主脚本跑在 UI 线程上（Electron 的主进程那样）：接口可以做成同步，但应用逻辑会直接推迟所有窗口的下一帧，违背「应用代码不上 UI 线程」。
- 主脚本跑在一个隐藏的页面里：不用自己写运行时，但它和全部窗口的页面共用渲染线程，Chromium 还会把隐藏的页面当作后台页面节流，并且要把它从 DevTools 的目标列表与退出计数里摘出去。
- 客户端自己先初始化 V8：Blink 随后设的 V8 标志会被一次性守卫跳过。
- 嵌入方自己做右键菜单、JS 对话框面板与查找面板（Chrome 那样）：`//content` 本来不带这些界面，做了就是每个平台一份，而缺省已经够用——右键没有菜单，对话框立即回答，查找留给 JS 接口。Electron 也只把它们交给应用。
- 把平台差异写成 `#[cfg]` 或公共文件里的条件编译：界面代码不是 Rust，条件编译会让一个文件长出五个平台的分支。平台代码一个平台一个目录，由 GN 选文件（第三节第 11 条）。
- 权限写在 `client.json` 里（0206 原先的做法）：配置只能表达一张静态表，改权限要改文件、重新打包，而且与窗口能力分成两套配置。现在规则由启动脚本的 `allow` 建立，和建窗在同一个文件、同一段代码里，`client.json` 已随 0208 删除。
- 用 `-webkit-app-region` 与各平台的可拖拽区域实现拖拽：它只做原生拖拽，不做透传；要嵌入方接 `SetSupportsDraggableRegions`、`DraggableRegionsChanged`，再由每个平台把区域转成命中测试，macOS 上还要 `views` 的 frame view。pointer 事件加 `move` 只用页面代码，平台层只有一个设置位置的原语；Wayland 的回退是一个原生 `drag`，仍然不需要区域。
- 用原生的 `performWindowDragWithEvent:`、`WM_NCLBUTTONDOWN` 一类同步拖拽循环：它占住 UI 线程，页面拿不到拖动过程，样式与吸附都要在原生里重做。`move` 是异步的，拖动过程留在页面手里。
