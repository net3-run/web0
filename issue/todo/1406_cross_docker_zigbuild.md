# 1406 Docker + cargo-zigbuild 交叉编译模板

目标包: web0_pack, web0_cli, web0_cfg
目标文件: ./template/app/cross/Dockerfile, ./template/app/cross/ci.yml, ./crate/tool/pack/src/docker.rs, ./crate/tool/cfg/src/manifest.rs
前置依赖: 1405

## 一、闭环目标

随应用模板交付一套交叉编译模板与宿主机调度：在 macOS 上跑 `web0 build --target all --docker`，容器负责 Linux（x64/arm64）、Windows（x64/arm64）与 Android（arm64/x64）六个目标，宿主机本机出 macOS（arm64/x64）与 iOS（arm64/sim）；在 Linux 上同一命令出 Linux/Windows/Android，Apple 目标给出明确的「只能在 macOS 构建」提示。

## 二、核心设计与规范要求

1. 容器模板 `template/app/cross/Dockerfile`：
   - 基础镜像固定一个 tag，`FROM ghcr.io/rust-cross/cargo-zigbuild:<tag>`，不用 `latest`；升级时只改这一行。镜像要装 `nightly` 工具链与 `rust-src`，因为仓库的 `rust-toolchain.toml` 钉 nightly、`.cargo/config.toml` 开了 `build-std = ["std", "panic_abort"]`；只装 stable 会在容器里直接失败。
   - 预装目标：`x86_64-unknown-linux-gnu`、`aarch64-unknown-linux-gnu`、`x86_64-pc-windows-msvc`、`aarch64-pc-windows-msvc`、`aarch64-linux-android`、`x86_64-linux-android`；`cargo-zigbuild` 与 `cargo-xwin` 各钉版本。
   - Android：Command-line Tools、NDK（带 16 KB 页对齐的 lld）、`build-tools`、JDK、`zstd`；`aapt2`/`apksigner`/`bundletool` 从 SDK 与树内 jar 取。
   - 不再预留 `APPLE_SDK_DIR`：Apple 目标只在 macOS 宿主机上构建，容器里做 macOS/iOS 交叉既不完整也不该作为产品路径。
2. 调度器 `docker.rs`：
   - 检测 `docker` 或 `podman`；`--pull` 才刷新镜像，平时用本地已有镜像；镜像不存在时按 `cross/Dockerfile` 构建一次。
   - 路由表是数据，不是分支：macOS 宿主上 4 个 Apple 目标本机跑，6 个非 Apple 目标进容器；Linux 宿主上 Linux/Windows/Android 进容器，macOS/iOS 直接报「需要 macOS 宿主机」并以非零退出码结束。表同时给 CI 用。
   - 挂载：项目目录、Cargo registry/git 缓存、Zig 缓存、`~/.cache/web0/engine/`；项目目录与缓存可写，容器不复制源码，也不在容器里另放一份 `web0.nt`。
   - 并行：六个目标按 CPU 与内存上限并行，默认并发 3；某个目标失败不取消其它已启动的目标，最后汇总失败列表。
   - glibc：`web0.nt` 的 `glibc`（默认 `.2.28`）拼到 `--target x86_64-unknown-linux-gnu.2.28`；只对 Linux 目标生效。
3. CI 模板 `template/app/cross/ci.yml`：GitHub Actions 写法，AtomGit 用同一张路由表改触发器即可；Linux runner 跑 Linux/Windows/Android 容器，macOS runner 跑 macOS/iOS 并签名；构建产物保留 30 天。Apple 的签名密钥只从 secrets 读，模板里不放明文。
4. `docker.rs` 只负责「在哪个宿主上用什么命令」的纯决策；真正执行走 `web0_pack` 的打包入口。命令构造要可单测，不把 `docker run` 拼在字符串里散落各处。
5. 与 Tauri 的差别：Tauri 的 CLI 不内置交叉调度，桌面产物各在自己的宿主机上编，示例工程用 cross-rs。本卡的混合调度是 web0 多出来的部分；容器的准备脚本与镜像声明分开放，每个目标在哪个宿主上编写成表。

## 三、测试

- `cargo test -p web0_pack`：路由表（macOS 宿主 4 个 Apple 本机、6 个容器；Linux 宿主 6 个容器、2 个 Apple 拒绝）、`docker run` 的挂载与工作目录、glibc 后缀、并发上限、失败汇总。
- Dockerfile 静态检查：基础镜像不是 `latest`、包含 nightly/rust-src/六个目标、包含 NDK 与 JDK；用脚本解析关键行，不启动容器。
- 真实交叉编译是人工/CI：在装有 Docker 的主机上 `docker build -f template/app/cross/Dockerfile .`，再交叉编 `crate/dev/plugin_example` 到 Linux x64/arm64、Windows x64、Android arm64，抽查 Android `.so` 的 16 KB 对齐。

## 四、相对参考路径

- https://github.com/tauri-apps/tauri/blob/dev/examples/api/src-tauri/Cross.toml
- ./template/app/cross/Dockerfile
- ./template/app/cross/ci.yml
- ./crate/tool/pack/src/lib.rs
- ./crate/dev/plugin_example/Cargo.toml

## 五、验收标准与执行命令

- `cargo test -p web0_pack` 全绿，`./sh/clippy.sh` 零警告。
- `docker build -f template/app/cross/Dockerfile .` 在 Docker 主机上通过；`web0 build --target all --docker` 的路由与失败汇总用假 `docker` 单测覆盖。
- 本机没有 Docker/Podman（2026-12-12 核对），容器构建与真实交叉编译是人工/CI 步骤，不在本机验收。

### 甄别记录（2026-12-12）

- 分类 **B**：需要 Docker/Podman 与交叉工具链，且最终要在 Windows/Linux/Android 上验证产物；本机只有 `zig` 与 `cargo-xwin`，没有容器运行时。
- 前提核对：`template/app/cross/` 与 `crate/tool/pack/src/docker.rs` 都不存在，属本卡新增；`ghcr.io/rust-cross/cargo-zigbuild:latest` 的 `latest` 不可复现，且镜像的 stable 工具链与本仓 `rust-toolchain.toml` 的 nightly、`.cargo/config.toml` 的 `build-std` 冲突，容器必须装 nightly + rust-src，否则第一次 `cargo build` 就失败；`cargo-zigbuild` 与 `cargo-xwin` 本机已装，可作为命令构造的对照；`crate/dev/plugin_example` 在，可当交叉编译的夹具。
- 依赖现状：1405 未完成，本卡的 `docker.rs` 与 `template/app/cross/` 都要等 1405 的打包入口定型；`template/app` 的其余文件由 1407 创建，本卡只建 `cross/` 子目录；`web0.nt` 目前没有 `glibc` 字段，`Manifest` 又开了 `deny_unknown_fields`，所以本卡要在 `crate/tool/cfg/src/manifest.rs` 加一个 `glibc: String`（默认 `.2.28`），否则清单校验会拒绝。
- 修订：删掉 `APPLE_SDK_DIR` 的 Linux 内 Apple 交叉路径；把 `latest` 改成固定 tag；补上 nightly/rust-src/build-std 的约束；删掉「最新 NDK/最新 tools」这类无法复现的写法，改成「钉版本、写进 Dockerfile」；CI 只保留一张矩阵表与 secrets 口径。
- 顺序：先写路由表与命令构造（本机单测），再写 Dockerfile 与 CI 模板；1405 归档后在 Docker 主机跑一次真实构建，最后用 `plugin_example` 抽查各平台产物。
