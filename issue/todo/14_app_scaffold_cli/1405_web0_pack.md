# 1405 5 端组包、静态壳与签名（web0_pack）

目标包: web0_pack
目标文件: ./crate/tool/pack/Cargo.toml, ./crate/tool/pack/src/lib.rs, ./crate/tool/pack/src/desktop.rs, ./crate/tool/pack/src/mobile.rs, ./crate/tool/pack/src/static_shell.rs
前置依赖: 0309, 1401, 1403, 1404

## 一、闭环目标

为全部 5 端 × x86/arm（10 个构建目标）实现统一应用打包与签名：自动编排插件（动态库加载或静态直连单文件薄壳）、写入 `1403` 生成的图标与自定义产品图、嵌入 `ui/` 前端与精简 `client.json`，并按各平台分发规范组装终包（默认零污染临时生成原生壳，按需支持 `eject`）。

## 二、核心设计与规范要求

1. 插件双路径编排与零污染静态启动壳（`static_shell.rs`）：
   - `dylib`（或 `rebuild(dylib)`）：用 `WEB0_META_OUT` 编译项目插件 crate，产出动态库置入目标 `plugin/<名>/`（iOS 为 `Frameworks/<名>.framework`），并向 `ui/.web0/` 生成 JSDoc `.js` 存根；
   - `static`（或 `rebuild(static)`）：在 `target/web0/gen/shell/` 自动生成极薄 Rust 启动壳工程，以 `feature = "static-plugin"` 依赖项目内全部插件 crate、收集 `web0_pl_static_<名>` 函数指针数组，直连 `web0_engine_static` 与 `link_flag.json` 系统库编出**单个原生可执行文件**（彻底免除 `dlopen` 与 macOS `disable-library-validation` / iOS 额外插件 framework 签名）。
2. 桌面 3 端（`desktop.rs`）：
   - **macOS (`aarch64-apple-darwin` / `x86_64-apple-darwin`)**：生成 `.app` bundle（`Info.plist`、`.icns`、托盘图、`ui/` 与 `client.json`），支持 `lipo` 合并双架构 Universal 包；`dylib` 模式自动写入 `com.apple.security.cs.disable-library-validation` 授权（`codesign.py:305`、`700`），`static` 模式直接原生签名并支持生成带 `dmg_bg` 产品图的 `.dmg`；
   - **Windows (`x86_64-pc-windows-msvc` / `aarch64-pc-windows-msvc`)**：向主程序 PE 注入多分辨率 `.ico` 与版本清单，整理便携 `.zip` 及带 `win_banner` 产品图的安装包目录；
   - **Linux (`x86_64-unknown-linux-gnu` / `aarch64-unknown-linux-gnu`)**：生成标准 AppDir（`.desktop`、`hicolor` 图标、可执行文件与资源）与 `.tar.zst` 分发包，符合 0802 最小系统库依赖审计。
3. 移动 2 端（`mobile.rs`，默认在 `target/web0/gen/` 生成，不污染源码根目录，`eject` 后转为显式目录）：
   - **Android (`aarch64-linux-android` / `x86_64-linux-android`)**：生成 Gradle / `aapt2` 工程，注入 `mipmap-*`、Adaptive Icon、启动图与 `assets/app/` + `assets/client.json`；插件 `.so` 置入 `lib/<abi>/` 并强制校验 ELF `LOAD` 段 16 KB 页对齐（Android 15+ 要求）；支持输出多 ABI 合并 APK 与 AAB；
   - **iOS (`aarch64-apple-ios` / `aarch64-apple-ios-sim`)**：生成 Xcode/`rules.gni` 工程与 `Info.plist`/`entitlements.plist`（不含 `web-browser-engine` 与 JIT 授权），注入无透明 `AppIcon.appiconset` 与启动图；`dylib` 模式打包签名插件 framework，`static` 模式直连单二进制；复用 `ios_app_ipa.gni` / `package_ipa.py` 规范输出 `.app` 与 `.ipa`。
4. 通用优化：静态前端与资源按文件时间戳 + SHA-256 增量拷贝；外部签名工具调用失败给出清晰上下文与修复建议（如缺少 Xcode 证书或 Android keystore）。
5. 对标 Tauri（2026-12-08 对照 tauri 2.13 与 tauri-bundler 2.11 的源码）：`tauri-bundler`、`tauri-utils`、`cargo-mobile2`、`tauri-macos-sign` 只当参考，不链接。它们全部直接依赖 `serde_json`，多数还依赖 `anyhow`，并且绑在 Tauri 自己的配置模型上。各端格式的做法照它的源码核对：macOS 的 entitlements 与 `codesign`、`ditto` 的调用在 `crates/tauri-bundler/src/bundle/macos/`，NSIS 的脚本模板在 `windows/nsis/`，AppImage 的 linuxdeploy 下载在 `linux/appimage/linuxdeploy.rs`，iOS 的组包它自己标着 experimental。能直接复用的只有 `tauri-winres`：构建期把 `.ico` 与版本信息写进 PE 资源，1403 产出的 `AppIcon.ico` 由它进 `web0.exe`。
6. macOS 的双架构照 Tauri 的 `universal-apple-darwin` 做：两个架构各编一遍再 `lipo` 合并。它是 10 个目标之外的可选目标，本卡不做，记在这里备查。

## 三、测试

- `cargo test -p web0_pack`：验证 `static_shell` 静态薄壳代码生成（插件入口表、JSDoc 存根、cargo 配置）、macOS `.app` / Linux AppDir / Android 清单与布局树生成正确，以及 ELF 16 KB 对齐校验函数测试。
- 宿主机 macOS 真机/本地端到端：`dylib` 与 `static` 两种模式各自打包示例应用（含插件与 SVG 图标），启动校验画面、图标及 `web0:` ESM 插件调用均正常。

## 四、相对参考路径

- https://github.com/tauri-apps/tauri/blob/dev/crates/tauri-bundler/src/bundle/
- https://github.com/tauri-apps/tauri/blob/dev/crates/tauri-build/src/lib.rs
- `./engine/src/build/config/apple/codesign.py:305`
- `./engine/src/build/config/apple/codesign.py:700`
- `./engine/src/build/config/android/rules.gni:3622`
- `./engine/src/build/config/ios/rules.gni:266`
- `./engine/src/build/config/ios/ios_app_ipa.gni`
- `./engine/src/build/config/ios/package_ipa.py`

## 五、验收标准与执行命令

- `cargo test -p web0_pack` 全绿，`./sh/clippy.sh` 零警告。
