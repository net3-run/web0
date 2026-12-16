# 1405 5 端组包、静态壳与签名（web0_pack）

目标包: web0_pack
目标文件: ./crate/tool/pack/Cargo.toml, ./crate/tool/pack/src/lib.rs, ./crate/tool/pack/src/desktop.rs, ./crate/tool/pack/src/mobile.rs, ./crate/tool/pack/src/static_shell.rs, ./crate/tool/pack/src/plugin.rs, ./crate/tool/pack/src/doc.rs, ./crate/tool/pack/src/engine.rs, ./crate/tool/pack/src/error.rs, ./crate/tool/pack/tests/shell.rs, ./crate/tool/pack/tests/layout.rs
前置依赖: 0309, 1401, 1403, 1404

## 一、闭环目标

为 5 端 × x86/arm 共 10 个目标打包应用：编译应用插件（动态库或静态直连）、写 1403 生成的图标与产品图、嵌入 `ui/` 与启动脚本 `main.js`，按各平台分发规范组装终包。默认在 `target/web0/gen/` 生成原生壳，不污染源码目录；需要深度定制时 `eject` 固化。

## 二、核心设计与规范要求

1. 插件两条路（`plugin.rs`）：
   - `dylib`（含 `rebuild(dylib)`）：`cargo build --manifest-path plugin/<名>/Cargo.toml --release --message-format=json`，环境带 `WEB0_META_OUT`；解析宏写出的记录（格式同 `script/lib/pluginMeta.js`，一行一条、TAB 分隔），得到插件名、函数与常量。产物按 0309 的规则放到 `plugin/<模块>/libweb0_<模块>.dylib`（Windows 无 `lib` 前缀，Android 为 `.so`）。JSDoc 存根写到 `plugin/<模块>/web0.<模块>.js`，不是 `ui/.web0/`；`doc.rs` 照 `script/lib/pluginDoc.js` 的类型映射生成（`bool→boolean`、`Vec<T>→T[]`、`Option<T>→T|undefined`、缓冲→`Uint8Array`、`async`→`Promise<T>` 等）。
   - `static`（含 `rebuild(static)`）：在 `target/web0/gen/shell/` 生成一个极薄 Rust 工程，`Cargo.toml` 以 `path` 依赖每个插件 crate 并打开 `features = ["static-plugin"]`，`main.rs` 收集 `web0_plugin_static_<名>` 函数指针放进 `web0_engine_cfg_t::static_plugin_li`，链接 `web0_engine_static` 与 `link_flag.json` 的系统库，编出单个可执行文件。`static` 模式的 `plugin_li` 必须是插件名，不能是路径；路径只用于 `dylib`。静态模式没有 `dlopen`，因此不需要 macOS 的 `disable-library-validation`，iOS 也不打包额外的插件 framework。
2. 桌面 3 端（`desktop.rs`）：
   - macOS：`.app` 的 `Contents/Resources/app/main.js` 是启动脚本，`ui/` 与它同级；`Contents/MacOS/plugin/` 放 `.dylib`（`loadPlugin` 按可执行文件目录找）；`Info.plist`、`.icns`、Hardened Runtime。`dylib` 模式在 entitlements 里写 `com.apple.security.cs.disable-library-validation`，`static` 模式不写。`--dmg` 时用 `1403` 的 `dmg_bg` 生成 `.dmg`；双架构 Universal 不属 10 个目标，本卡不做。
   - Windows：`tauri-winres` 在构建期把 `.ico` 与版本信息写进薄壳 PE；输出便携 zip 与带 `win_banner` 的安装目录。`static` 目标是单 exe。
   - Linux：AppDir（`.desktop`、`hicolor` 图标、可执行文件、资源）与 `.tar.zst`；系统库不进包，依赖口径沿用 0802。
3. 移动 2 端（`mobile.rs`）：
   - Android：生成 Gradle/aapt2 工程，`mipmap-*`、Adaptive Icon、启动图、`assets/app/main.js` 与 `assets/app/ui/`；插件 `.so` 放 `lib/<abi>/`；校验 ELF `LOAD` 段 16 KB 页对齐；输出多 ABI APK 与 AAB。工程默认在 `target/web0/gen/android/`。
   - iOS：生成 Xcode 工程与 `Info.plist`/`entitlements.plist`（不含 `web-browser-engine` 与 JIT 授权），`AppIcon.appiconset` 与启动图；`dylib` 模式打插件 framework 并签名，`static` 模式直连单二进制；`.app`/`.ipa` 的目录与签名按 `ios_app_ipa.gni`、`package_ipa.py` 的口径。工程默认在 `target/web0/gen/ios/`。
   - `eject <android|ios>` 把生成目录复制到 `app/<名>/native/` 并把 `web0.nt` 的 `eject` 字段写回，后续构建直接用固化目录。
4. 引擎供给（`engine.rs`）：调用 `web0_engine` 的缓存解析；`--engine-dir`、`--mirror`、`--rebuild` 原样透传。找不到引擎产物时停在打包之前，不生成半成品。
5. 增量：静态前端与资源按 mtime + SHA-256 判断，未变的文件不重写；生成的 shell 工程内容不变时不动 `Cargo.toml`，避免每次触发 cargo 重编。
6. 报错要带上下文：缺 Xcode/codesign、缺 Android SDK/keystore、缺 `link_flag.json`、插件没写元数据，各自给出可执行的修复命令；不静默降级到另一种模式。
7. 对标 Tauri：`tauri-bundler`、`tauri-utils`、`cargo-mobile2`、`tauri-macos-sign` 只读源码当参考，不链接；它们依赖 `serde_json`/`anyhow` 并绑在 Tauri 的配置模型上。唯一复用的是 `tauri-winres`，只用于 Windows PE 资源。各端做法按它的源码核对：macOS 的 entitlements/codesign/ditto 在 `crates/tauri-bundler/src/bundle/macos/`，NSIS 模板在 `windows/nsis/`，AppImage 的 linuxdeploy 下载在 `linux/appimage/linuxdeploy.rs`；iOS 组包它自己标着 experimental，不照抄。

## 三、测试

- `cargo test -p web0_pack`：
  - `static_shell` 生成的 `Cargo.toml`/`main.rs` 含全部插件入口、`static-plugin` 特性与 `link_flag.json` 的库；两份不同插件清单生成结果可快照比对。
  - `plugin.rs` 的元数据解析、产物命名、JSDoc 类型映射（含 async、资源、元组、`Option`）用夹具记录，不跑 cargo。
  - macOS `.app`、Linux AppDir、Android 清单与目录树用临时目录生成并断言路径；ELF 16 KB 对齐校验函数用构造的 program header 测正反例。
- 宿主机 macOS 端到端：1401 归档后，用 `dylib` 与 `static` 各打一个示例应用（含插件与 SVG 图标），启动后页面、图标、`web0:` ESM 插件调用都正常；`static` 包不含 `libweb0_engine.dylib`，`dylib` 包含。
- 其它平台的构建与安装是人工/CI：Windows、Linux、Android、iOS 各在对应主机跑一次。

## 四、相对参考路径

- https://github.com/tauri-apps/tauri/blob/dev/crates/tauri-bundler/src/bundle/
- https://github.com/tauri-apps/tauri/blob/dev/crates/tauri-build/src/lib.rs
- ./engine/src/build/config/apple/codesign.py:305
- ./engine/src/build/config/android/rules.gni:3618
- ./engine/src/build/config/ios/rules.gni:266
- ./engine/src/build/config/ios/ios_app_ipa.gni
- ./engine/src/build/config/ios/package_ipa.py
- ./script/lib/pluginBuild.js
- ./script/lib/pluginDoc.js
- ./script/lib/pluginMeta.js

## 五、验收标准与执行命令

- `cargo test -p web0_pack` 全绿，`./sh/clippy.sh` 零警告。
- macOS 本机：`cargo run -p web0_cli -- build --target mac-arm64 --mode dylib` 与 `--mode static` 各产出一个可启动的应用；页面、图标与插件调用通过（1407 落地后用它跑，1407 之前用 `web0_pack` 的测试入口）。
- Windows/Linux/Android/iOS 的产物在对应主机人工/CI 验证；本机只验收 macOS。

### 甄别记录（2026-12-12）

- 分类 **B**：Rust 包与代码生成测试本机可做，但卡覆盖 5 端组包与签名，真实产物必须 Windows/Linux/Android/iOS 的工具链与主机；macOS 的 dylib/static 端到端要等 1401。
- 前提核对：`crate/tool/pack` 不存在，属本卡新增；`WEB0_META_OUT` 是真实的环境变量（`script/lib/pluginBuild.js`）；JSDoc 路径实际是 `<out>/plugin/<模块>/web0.<模块>.js`（0309），卡里原先写的 `ui/.web0/` 不成立，已改；`template/app` 整目录还不存在（1407 创建），本卡的模板输入在 1407 之前用 `app/sysinfo` 与 `crate/dev/plugin_example` 代替；`link_flag.json` 由 1401 产出，未归档前本卡只能按约定名读；托盘 `web0_plugin_tray` 是随客户端发布的内置插件，不在应用 `plugin_li` 里，打进 `plugin/` 由 1203/发布流程负责，本卡只打包应用插件。
- 依赖现状：0309、1403 已归档；1401 未完成（共享库/静态库与 `static-plugin` 特性还不存在），1404 未完成（缓存解析接口未定）；所以本卡先做 `plugin.rs`/`doc.rs`/`static_shell.rs` 的纯生成与测试，真实组包等 1401/1404。
- 修订：删掉 `ui/.web0/` 的 JSDoc 路径；删掉「`static` 模式 iOS 额外签名」的表述，静态模式本来就没有额外 framework；补上 `plugin.rs`/`doc.rs`/`engine.rs` 三个目标文件（元数据解析、JSDoc、引擎供给都要落在 Rust）；把「对标 Tauri」收成参考与唯一可复用项；验收拆成本机 `cargo test`、macOS 端到端与其它平台人工/CI。
- 顺序：先做元数据/JSDoc/静态壳生成与布局测试（本机，纯 Rust），1401 归档后做 macOS dylib 端到端，1404 归档后接缓存与 `--engine-dir`；Android/iOS 等 1004/1104。
