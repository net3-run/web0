# 1407 统一脚手架 CLI（web0_cli / clap_args）

目标包: web0_cli
目标文件: ./crate/tool/cli/Cargo.toml, ./crate/tool/cli/src/main.rs, ./crate/tool/cli/src/cmd/mod.rs, ./crate/tool/cli/src/cmd/new.rs, ./crate/tool/cli/src/cmd/icon.rs, ./crate/tool/cli/src/cmd/dev.rs, ./crate/tool/cli/src/cmd/build.rs, ./crate/tool/cli/src/cmd/plugin.rs, ./crate/tool/cli/src/cmd/engine.rs, ./crate/tool/cli/src/cmd/eject.rs, ./crate/tool/cli/src/cmd/doctor.rs, ./template/app/web0.nt, ./template/app/main.js, ./template/app/ui/index.html, ./template/app/ui/main.js, ./template/app/asset/logo.svg
前置依赖: 1405, 1406

## 一、闭环目标

交付单一 Rust CLI `web0`：建项目、裁图标、开发热重载、插件构建、三模式跨 5 端 10 架构打包、环境体检。应用开发者只装这一个二进制，不需要 Bun；`web0 new` 出来的项目开箱能 `web0 dev` 与 `web0 build`。

## 二、核心设计与规范要求

1. 命令行用 `clap_args`（0.1.9，已在本地 registry）派生版本/帮助与子命令；每个子命令一个文件，只管参数解析与打印，逻辑调用 `web0_cfg`、`web0_icon`、`web0_engine`、`web0_pack`。跨命令共用的放 `src/cmd/mod.rs` 旁的 `helpers` 模块；对 cargo 的调用单独一层，换后端只改这一处。
2. 子命令：
   - `web0 new <name> [--mode dylib|static|rebuild] [--logo <svg>] [--no-plugin]`：复制整个 `template/app/` 到 `<name>/`，替换 `web0.nt` 的 `name`/`id`/`version`/`link_mode`/`plugin_li`，初始化 git，跑一次图标预览。模板里的 `cross/`、`test/`、`AGENTS.md` 都随目录复制（前两者由 1406、1504 放入）。
   - `web0 icon [--logo <svg>] [--crop x,y,w,h] [--pad <f>] [--bg <hex>] [--radius <f>]`：调用 `web0_icon` 生成 5 端图标与产品图；`--crop` 与清单的 `icon_crop` 同义，取 0..1 的份额，四个数分别是 x、y、宽、高。
   - `web0 dev [--mode dylib|static] [--no-watch] [--chrome]`：编插件、写 JSDoc、拉起客户端；`--watch` 监听插件 `src/` 与 `Cargo.toml`，增量重编、更新 JSDoc、重启客户端；`--chrome` 直接用系统 Chrome 跑页面（1504 的 `server.rs`），不启动客户端。dev 的启动、脚本解析、截图与比对复用 `web0_cdp` 的库（1504），不复制一份。
   - `web0 build [--target <all|host|mac-arm64|...>] [--mode dylib|static|rebuild] [--docker] [--engine-dir <path>] [--mirror <url>] [--release] [--out <dir>]`：编排插件、图标、引擎与组包；`--docker` 走 1406 的调度；`--engine-dir`/`--mirror` 透传 1404；`--release` 用 release profile。
   - `web0 plugin new <name>` / `web0 plugin build [--target ...] [--watch]`：0309 的插件脚手架与构建，Rust 侧重写元数据解析与 JSDoc（1405 的 `plugin.rs`/`doc.rs`），不调用 Bun。
   - `web0 engine list|pull|build|pack|clean`：1404 的缓存、镜像、重编与打包。
   - `web0 eject <android|ios>`：1405 的固化。
   - `web0 doctor [--docker]`：检查 Rust nightly、`rust-src`、`zig`/`cargo-zigbuild`、`cargo-xwin`、Docker/Podman、Android SDK/NDK/JDK、Xcode/codesign、引擎缓存；每条缺失给一行可复制执行的修复命令。
3. 模板 `template/app/`：
   - `web0.nt`：`name`、`id`、`version`、`logo`、`ui_dir: ui`、`start: main.js`、`link_mode: dylib`、`engine_preset: preset-standard`；带插件时 `plugin_li` 写插件名。注释说明每个字段，不写 `window` 尺寸，窗口由启动脚本决定。
   - `main.js`：先 `import { name, loadPlugin, allow } from 'web0:app'`，`name('<name>')`、`loadPlugin(plugin_li)`（`--no-plugin` 时省略）、`allow('app://localhost', ['*'])`；再用动态 `import('web0:window')`：成功就 `open({ url: 'ui/index.html', width: 1280, height: 800, cap_li: ['win:read', 'win:write'] })`，失败则 `import { load } from 'web0:app'` 并 `load('ui/index.html')`。不要在顶层静态 `import ... from 'web0:window'`，否则移动端整份脚本加载失败。
   - `ui/index.html` + `ui/main.js`：纯 JS ESM、无 TS、无 `class`；有插件时 `import { ... } from 'web0:<name>'`，无插件时只有 DOM 与 CSS。
   - JSDoc 存根与插件产物在 `plugin/<模块>/`，不在 `ui/.web0/`；模板的 JSDoc 由 `web0 plugin build` 生成。
   - `asset/logo.svg` 是 1403 的输入；`web0 new` 之后 `web0 icon` 立即能出图。
4. 分层照 Tauri 的 CLI：一个 `enum Command` 列出全部子命令，每个子命令一个文件；`helpers/` 放跨命令逻辑；cargo 调用单独包一层。`web0 dev` 与 `web0-cdp run` 共用 1504 的 launch/spec/compare 三个模块。
5. 报错与退出码：常量化；参数冲突（iOS 开 `jit`、`--mode static` 同时给 `--docker`、无证书要求签名）在启动构建前拦截并打印原因；不静默降级。`--help` 与 `--version` 由 `clap_args` 生成。
6. 不引入 Bun：CLI 自身、`web0.nt` 解析、插件构建、图标、组包全部 Rust；只有 1404 的 `rebuild` 维护者路径会调用 `bun script/build.js`，且在缺 Bun 时明确报错。

## 三、测试

- `cargo test -p web0_cli`：`clap_args` 的全子命令与别名解析；`web0 new` 在临时目录生成 `web0.nt`、`main.js`、`ui/`、`asset/logo.svg`、`cross/`（1406 之后）与 `test/`（1504 之后），断言 `plugin_li` 与 `link_mode`；`web0 icon` 生成 5 端图标；`web0 eject android` 固化目录并写回清单；`doctor` 在缺工具时给出修复命令。
- `web0 dev --chrome` 用系统 Chrome 跑 `template/app/test/main.nt`，不启动客户端；`web0 build --mode dylib` 与 `--mode static` 的 macOS 端到端在 1401/1405 归档后人工验收。
- 帮助与错误：无参数、未知子命令、`--target` 拼错、iOS + `jit` 都返回非零退出码与一行原因。

## 四、相对参考路径

- https://github.com/tauri-apps/tauri/blob/dev/crates/tauri-cli/src/lib.rs
- ./crate/tool/cfg/src/lib.rs
- ./crate/tool/icon/src/lib.rs
- ./crate/tool/engine/src/lib.rs
- ./crate/tool/pack/src/lib.rs
- ./crate/dev/cdp/src/lib.rs
- ./skill/rust.md

## 五、验收标准与执行命令

- `cargo test -p web0_cli` 全绿，`./test.sh` 全绿，`./sh/clippy.sh` 零警告。
- `cargo run -p web0_cli -- new /tmp/demo_app` 生成完整模板；`cargo run -p web0_cli -- icon` 在模板目录生成 5 端图标；`cargo run -p web0_cli -- doctor` 列出本机缺的工具。
- macOS 端到端是人工步骤：1401/1405 归档后，`web0 new demo` → `web0 dev` → `web0 build --mode dylib` 与 `--mode static` 各跑一次；`--docker` 的跨平台构建在 CI/有容器的主机上验收。

### 甄别记录（2026-12-12）

- 分类 **B**：CLI 与模板本身是 Rust 包、本机可编可测，但卡的端到端是 `web0 dev`/`web0 build` 打出可运行应用，依赖 1405/1406 与 1401 的引擎产物；`web0 build --docker` 还要容器，所以整卡按 B 排。
- 前提核对：`crate/tool/cli` 与 `template/app/` 都不存在，属本卡新增；`clap_args` 0.1.9 在本地 registry，可用；`template/plugin/` 与 `script/pluginNew.js` 在，插件脚手架可照它写；`WEB0_META_OUT` 与 JSDoc 的目录规则已由 0309 定稿，JSDoc 在 `plugin/<模块>/web0.<模块>.js`，不是 `ui/.web0/`；`app/pet/main.js` 是现成的主脚本样例（`web0:app`/`web0:window`、`open`、`loadPlugin`），模板照它的形态写；`app/sysinfo` 没有根 `main.js`，它的 `web0.nt` 还写着 `start: index.html`，正好说明模板必须自带启动脚本。
- 依赖现状：1405、1406 都未完成；1401 未完成（引擎三形态），1404 未完成（engine 子命令的后端），1504 未完成（`dev --chrome` 与 `web0-cdp run` 的复用）。本卡的 `new`/`icon`/`doctor` 与模板生成可以先做并用 `cargo test` 验收，`dev`/`build` 等 1401/1405/1406，`dev --chrome` 另等 1504。
- 修订：目标文件补全各子命令文件与 `asset/logo.svg`；删掉 `ui/.web0/` 的 JSDoc 路径；把模板 `main.js` 的静态 `web0:window` 导入改成动态导入，保证同一份脚本在移动端也能加载；补上 `web0 dev --chrome` 与复用 1504 的说明；明确 `--crop` 是 0..1 份额，与 `icon_crop` 同义。
- 顺序：先做 CLI 骨架、模板与 `new`/`icon`/`doctor`（本机，纯 Rust），再等 1405 接 `plugin`/`engine`/`eject`，等 1401 接 `build` 的 macOS 端到端，等 1504 接 `dev --chrome`，最后接 1406 的 `--docker`。
