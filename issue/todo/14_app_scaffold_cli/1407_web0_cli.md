# 1407 统一脚手架 CLI（web0_cli / clap_args）

目标包: web0_cli
目标文件: ./crate/tool/cli/Cargo.toml, ./crate/tool/cli/src/main.rs, ./crate/tool/cli/src/cmd/mod.rs, ./template/app/web0.nt, ./template/app/main.js, ./template/app/ui/index.html, ./template/app/ui/main.js
前置依赖: 1405, 1406

## 一、闭环目标

交付开发者面向全生命周期的单一 Rust CLI 工具 `web0`（基于 `clap_args` 解析命令行参数），内置精简项目模板与交叉编译容器模板，统一收口项目创建、SVG 图标裁剪、开发热重载、插件构建（含纯 JS JSDoc 存根）、三模式跨 5 端 10 架构构建打包与环境体检，实现「一个二进制、零 Bun 依赖、开箱跨 5 端」。

## 二、核心设计与规范要求

1. 命令行架构（基于 `clap_args` 自动接管版本/帮助与子命令派生，遵守 `./skill/rust.md` 规范拆分各子命令模块到 `src/cmd/`）：
   - `web0 new <name> [--mode dylib|static|rebuild] [--logo <svg>] [--no-plugin]`：从内置 `./template/app/` 释放极简项目骨架（`web0.nt`、`main.js`、`asset/logo.svg`、`ui/index.html`、`ui/main.js`、可选 `plugin/`、`cross/Dockerfile`、`cross/ci.yml`），自动初始化 git 与初始图标预览；
   - `web0 icon [--logo <svg>] [--crop x,y,w,h] [--pad <f>] [--bg <hex>] [--radius <f>]`：单独触发 `web0_icon` 预览或重生成 5 端图标与自定义产品图（启动图、托盘图、安装包图）；
   - `web0 dev [--mode dylib|static] [--no-watch]`：在开发态拉起窗口热加载 `ui/`，并监听 `plugin/` Rust 源码变更自动增量重编动态库/静态壳、更新 `ui/.web0/*.js` JSDoc 存根并重启客户端（收口 0309 的用户侧热重建工作流）；
   - `web0 build [--target <all|host|mac-arm64|...>] [--mode dylib|static|rebuild] [--docker] [--engine-dir <path>] [--mirror <url>] [--release]`：一键编排插件 + 图标 + 引擎 + 5 端组包签名，支持 `--docker` 混合跨平台一键出全 5 端 10 架构；
   - `web0 plugin new <name>` / `web0 plugin build [--target ...] [--watch]`：独立或项目内插件脚手架与构建（收口 0309 的用户侧插件工具）；
   - `web0 engine list | pull | build | pack | clean`：管理本地引擎缓存、拉取/自编/打包内核分发包；
   - `web0 eject <android|ios>`：当需要深度定制原生生命周期代码时，把 `target/web0/gen/` 下的原生壳固化到项目目录并自动写回 `web0.nt`；
   - `web0 doctor [--docker]`：检查 Rust 工具链、`zigbuild`/`cargo-xwin`、Docker、Android SDK/NDK、Xcode/codesign 及 `web0` 引擎缓存状态，给出可直接复制执行的修复命令。
2. 内置精简项目模板 `./template/app/`：
   - `web0.nt`：带详细中文/英文注释的 NestedText 默认配置，默认 `link_mode: dylib`、`engine_preset: preset-standard`；
   - `ui/index.html` + `ui/main.js`：纯 JS（无 TS、无 `class`）、ESM 按需导入示例，开箱即带 `ui/.web0/` JSDoc 补全存根指引；
   - `main.js`：应用根目录下的主脚本（1604 的入口），默认 `start` 指向它。它先 `import { allow } from 'web0:app'` 并调 `allow('app://localhost', ['*'])` 声明权限，再 `import { open } from 'web0:window'` 创建初始窗口，窗口参数直接写在 `open` 的参数里；页面同样用 `import` 拿内置模块（1603）。同一个模板在移动端 `import { load } from 'web0:app'`，用动态 `import('web0:window')` 是否成功判断平台。
   - 模板的权限只写一行 `allow('app://localhost', ['*'])`，注释说明 `*` 是全部权限与插件，正式应用按需收窄；权限与窗口形态都写在这一个启动脚本里。
3. 分层照 Tauri 的 CLI：一个 `enum Commands` 列出全部子命令，每个子命令一个文件，只管参数与打印；跨子命令共用的逻辑放 `helpers/`，对 cargo 的调用单独包一层（Tauri 叫 `interface/rust`），换构建后端时只改这一处。`web0 dev` 吸收 `web0-cdp` 的 `run`（1504）之后，也是这样一个子命令文件。
4. 清晰报错与零静默降级：退出码常量化，参数冲突（如 iOS 启用 `jit` 或无签名证书做 `ipa`）在启动构建前第一时间拦截并打印原因。

## 三、测试

- `cargo test -p web0_cli`：`clap_args` 命令行参数解析覆盖全子命令与别名；端到端 CLI 测试在临时目录跑通 `web0 new demo_app` -> `web0 icon` -> `web0 eject android`，断言生成的 `web0.nt`、`cross/Dockerfile`、5 端图标及目录结构完整。
- 宿主机实机验收：`web0 new` 建项目后分别以 `--mode dylib` 与 `--mode static` 在 macOS 跑通 `web0 dev` 与 `web0 build`。

## 四、相对参考路径

- https://github.com/tauri-apps/tauri/blob/dev/crates/tauri-cli/src/lib.rs
- `./crate/tool/cfg/src/lib.rs`
- `./crate/tool/icon/src/lib.rs`
- `./crate/tool/engine/src/lib.rs`
- `./crate/tool/pack/src/lib.rs`
- `./skill/rust.md`

## 五、验收标准与执行命令

- `cargo test -p web0_cli` 与 `./test.sh` 全绿，`./sh/clippy.sh` 零警告。
