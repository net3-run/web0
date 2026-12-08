# blink_webview 开发规划

本规划把仓库从旧方向（Tauri 运行时）的工作区骨架，推进到一个五平台单进程多线程的剪裁版浏览器客户端，加一套把 Rust 函数注入 V8 的插件 SDK。架构总纲、特性矩阵与五平台对照见 [../index.md](../index.md)。

## 路线

1. **工具台与重组（P01）**：工作区、校验工具、Chromium fork 子仓、`patch.js` 与特性生成器是按旧方向建起来的，0106 把工作区重组到新方向。
2. **macOS 客户端与插件 SDK（P02–P03）**：先在宿主机 macOS 上跑通客户端，即单进程、原生窗口、加载本地文件或网址；再交付插件 C ABI 与 Rust SDK，依次是同步直调、GC 管理、零拷贝、异步、快速调用、回调与对象，最后收尾脚手架与测试台。
3. **分层裁剪（P04–P07）**：Tier A 原生 GN 裁剪与资源内嵌、V8 三档与 Graphite 加 Dawn、Tier B 特征补丁、Tier C 深水区。默认构建像 Chrome，每关一个特性，以行为与体积差验收。
4. **扩面与收尾（P08–P12）**：Linux、Windows、Android 依次适配；iOS 以真机探针为闸门，无 JIT、去掉两个受授权保护的系统框架、插件做成 framework；最后是 Chrome 自动升级、基准台、客户端发布打包与文档收尾。

## 工期

共 12 个工期、64 张卡。

<!-- plan:phase start -->
| 工期 | 名称 | 卡数 | 待开发 | 进行中 | 待审查 | 已归档 |
|---|---|---|---|---|---|---|
| P01 | [骨架、同步与工具台](./01_repo_pipeline/README.md) | 6 | 1 | 0 | 0 | 5 |
| P02 | [macOS 客户端内核](./02_embed_core_mac/README.md) | 5 | 5 | 0 | 0 | 0 |
| P03 | [插件 C ABI 与 Rust SDK](./03_plugin_abi/README.md) | 9 | 9 | 0 | 0 | 0 |
| P04 | [Tier A 原生 GN 裁剪与资源内嵌](./04_trim_tier_a/README.md) | 5 | 5 | 0 | 0 | 0 |
| P05 | [V8 分层裁剪与 Graphite + Dawn](./05_modern_v8_gpu/README.md) | 4 | 4 | 0 | 0 | 0 |
| P06 | [Tier B 特征补丁原子裁剪](./06_trim_tier_b_img_blink/README.md) | 11 | 11 | 0 | 0 | 0 |
| P07 | [Tier C 深水区微内核裁剪](./07_trim_tier_c_deep/README.md) | 6 | 6 | 0 | 0 | 0 |
| P08 | [Linux 客户端](./08_platform_linux/README.md) | 3 | 3 | 0 | 0 | 0 |
| P09 | [Windows 客户端](./09_platform_win/README.md) | 3 | 3 | 0 | 0 | 0 |
| P10 | [Android 客户端](./10_platform_android/README.md) | 4 | 4 | 0 | 0 | 0 |
| P11 | [iOS 客户端（无 JIT）](./11_platform_ios/README.md) | 4 | 4 | 0 | 0 | 0 |
| P12 | [升级、基准与客户端发布](./12_upgrade_bench_release/README.md) | 4 | 4 | 0 | 0 | 0 |
<!-- plan:phase end -->

## 卡片格式与编号

文件名遵循 `PPMM_主题.md`（`PP` 为两位工期号，`MM` 为两位序号，如 `0101_workspace_skeleton.md`）。

每张卡顶部三行固定为 `目标包:`、`目标文件:`、`前置依赖:`，正文固定五段：

1. 一、闭环目标
2. 二、核心设计与规范要求
3. 三、测试
4. 四、相对参考路径
5. 五、验收标准与执行命令

## 实现参考

- `./engine/src/`：内核源码树，发行 tag `161.0.8207.0`，由 `bun script/chromiumSync.js --init --sync` 拉取；卡片里形如 `./engine/src/<路径>:<行号>` 的引用都对着它。GN 开关、`//content` 的单进程与各平台视图宿主、iOS 对 BrowserEngineKit 的依附点都在这里。
- `./engine/src/v8/`：tag 的 DEPS 钉住的 V8。快速调用、弱回调、外部 backing store 的头文件，以及 `v8_enable_lite_mode`、`v8_enable_drumbrake` 的推导链。
- `./engine/src/third_party/depot_tools/`：同一次同步带进来的 `gclient`、`gn` 与 `ninja`，版本与 tag 一致。
- [napi-rs](https://github.com/napi-rs/napi-rs)：插件注册、借用与拥有成对的缓冲类型、外部 backing store 的参考。它没有用 V8 快速调用，异步靠每个插件一份进程级 Tokio。
- [deno](https://github.com/denoland/deno) 的 `deno_core`：过程宏、快速调用签名推导、异步任务在 JS 线程上立即轮询的参考。

## 派发与验收

开发严格执行 `./AGENTS.md`：

1. 开发前阅读 `./skill/rust.md` 或 `./skill/js.md` 规范；定位符号优先使用 `./search.sh`。
2. 认领前置依赖已全部归档的卡片，移至 `issue/ing/` 后开发。
3. 完成后运行 `./test.sh` 与 `./sh/clippy.sh`（禁用 `allow` 绕过警告），开子代理按规范审查优化，并按 `./skill/doc.md` 修订文档后归档。
