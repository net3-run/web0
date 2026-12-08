# 1406 Docker + cargo-zigbuild 交叉编译模板

目标包: web0_pack, web0_cli
目标文件: ./template/app/cross/Dockerfile, ./template/app/cross/ci.yml, ./crate/tool/pack/src/docker.rs
前置依赖: 1405

## 一、闭环目标

随脚手架项目模板一并交付开箱即用的交叉编译模板（基于最新 `cargo-zigbuild:latest` 容器镜像）与宿主机自动调度器：在单台 macOS 或 Linux 开发机上运行 `web0 build --target all --docker`，容器透明负责 Linux（x64/arm64）、Windows（x64/arm64 MSVC）与 Android（arm64/x64）交叉构建与打包，macOS 宿主机本机直出 macOS（arm64/x64）与 iOS（arm64/sim），实现一条命令稳定输出跨 5 端 10 架构产物。

## 二、核心设计与规范要求

1. 交叉编译容器模板 `./template/app/cross/Dockerfile`（版本均取 `latest`）：
   - 基础镜像固定 `FROM ghcr.io/rust-cross/cargo-zigbuild:latest`（内置最新 `zig`、`cargo-zigbuild` 与多架构 Rust 工具链）；
   - 安装最新 `cargo-xwin`（`x86_64-pc-windows-msvc` / `aarch64-pc-windows-msvc` 的 Windows SDK/CRT 与 MSVC 交叉链接，精确兼容 `web0_engine_static` 静态库）；
   - 安装最新 Android Command-line Tools、最新 NDK（自带 16 KB 页对齐支持 `lld`）、`build-tools`、`zstd` 与 JDK（运行容器内 `aapt2`/`apksigner`/`bundletool`）；
   - 通过 `rustup target add` 预装 Linux（`x86_64` / `aarch64-unknown-linux-gnu`）、Windows（`x86_64` / `aarch64-pc-windows-msvc`）、Android（`aarch64` / `x86_64-linux-android`）目标；
   - 预留可选环境变量 `APPLE_SDK_DIR`（供高级用户挂入自备 Apple SDK 在 Linux 容器内用 `cargo zigbuild` 实验性交叉构建 macOS/iOS 未签名二进制）。
2. 混合交叉编译调度器（`./crate/tool/pack/src/docker.rs`）：
   - 自动检测 `docker` / `podman` 可用性，支持按 `cross/Dockerfile` 自动构建/更新镜像（`web0 doctor --docker` 或 `--pull` 刷新 `latest`）；
   - **混合路由**：在 macOS 宿主机执行 `--target all --docker` 时，macOS (`arm64`/`x64`) 与 iOS (`arm64`/`sim`) 走本机 Xcode/codesign 原生打包，Linux / Windows / Android 6 个目标自动派发进 Docker 容器并支持并行调度；在 Linux 宿主机下 Linux / Windows / Android 走容器，若无 Apple SDK 则对 macOS/iOS 给出明确提示与 CI 指引；
   - **持久化缓存卷挂载**：把项目工作区、宿主机 Cargo registry/git 缓存、Zig 缓存与 `~/.cache/web0/engine/` 引擎缓存只读/持久化挂载进容器，保证第二次交叉编译秒级增量完成；
   - **glibc 兼容锚定**：Linux 目标支持在 `web0.nt` 中配置最低 glibc（默认 `.2.28`），调度器自动拼接到 `cargo zigbuild --target x86_64-unknown-linux-gnu.2.28` 确保产物兼容主流发行版。
3. Tauri 的 CLI 没有内置交叉编译调度：桌面产物各在自己的宿主机上编，iOS 的命令只在 macOS 上编入，示例工程用 cross-rs（`Cross.toml` 加一个挂卷的 `.setup-cross.sh`）。本卡的混合调度是 web0 多出来的部分，照原计划做。两点照它：容器的准备脚本与镜像声明分开放，准备脚本只在镜像之外挂卷的东西变化时才动；每个目标在哪个宿主机上编，写成一张表放进模板，给人看也给 CI 用。
4. CI 矩阵模板 `./template/app/cross/ci.yml`：配套生成一条标准 GitHub/AtomGit 工作流模板（Linux Runner 跑 Docker 镜像出 Linux/Win/Android，macOS Runner 出 macOS/iOS 签名包并合并发布）。

## 三、测试

- `cargo test -p web0_pack`：测试混合目标路由表（macOS 宿主机下 4 个 Apple 目标走本机、6 个非 Apple 目标派发容器）、`docker run` 挂载卷与 `glibc` 后缀命令构造；校验 `cross/Dockerfile` 静态语法与基础镜像/工具清单。
- 在具备 Docker 环境的宿主机实测容器镜像构建与交叉编出 `plugin_example`（Linux x64/arm64 `.so`、Windows x64 `.dll`、Android arm64 `.so` 并抽查 16 KB 对齐）。

## 四、相对参考路径

- https://github.com/tauri-apps/tauri/blob/dev/examples/api/src-tauri/Cross.toml
- `./template/app/cross/Dockerfile`
- `./template/app/cross/ci.yml`
- `./crate/tool/pack/src/lib.rs`

## 五、验收标准与执行命令

- `cargo test -p web0_pack` 全绿；`docker build -f template/app/cross/Dockerfile .` 在容器宿主机构建通过并跑通混合调度。
