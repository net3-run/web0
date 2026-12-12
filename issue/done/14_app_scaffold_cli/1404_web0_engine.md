# 1404 引擎缓存、镜像下载与源码重编（web0_engine）

目标包: web0_engine
目标文件: ./crate/tool/engine/Cargo.toml, ./crate/tool/engine/src/lib.rs, ./crate/tool/engine/src/cache.rs, ./crate/tool/engine/src/fetch.rs, ./crate/tool/engine/src/mirror.rs, ./crate/tool/engine/src/rebuild.rs, ./crate/tool/engine/src/pack.rs, ./crate/tool/engine/src/error.rs, ./crate/tool/engine/tests/fetch.rs, ./crate/tool/engine/tests/pack.rs
前置依赖: 1401, 1402

## 一、闭环目标

`web0_engine` 是脚手架三模式的引擎供给层：`dylib`/`static` 走本地缓存、`--engine-dir` 或镜像下载；`rebuild` 复用仓库的 `script/build.js` 按 `web0.nt` 的特性重编 `web0:web0_engine` / `web0:web0_engine_static`，结果回写缓存；`pack` 把一份缓存打成可分享的 `.tar.zst` 加 `.sha256`。

## 二、核心设计与规范要求

1. 缓存布局：根目录 `WEB0_CACHE_DIR` 或 `~/.cache/web0/engine/`，下面 `<ver>/<target_triple>/<link_mode>/<build_key>/`。一份完整的缓存含 `libweb0_engine.*` 或 `libweb0_engine_static.a`、`web0_engine.h`、`web0.pak`、`icudtl.dat`、`v8_context_snapshot.bin`（按平台有则带）与 `engine_meta.nt`；`static` 模式另带 `link_flag.json`。`engine_meta.nt` 用 `serde_nt` 读，字段是版本、目标、模式、`build_key`、产物文件名与 SHA-256。
2. 镜像下载（`fetch.rs` + `mirror.rs`）：`mirror_url` 来自 `web0.nt`，`--mirror` 覆盖；**没有默认官方源**，因为引擎分发包要由本卡的 `pack` 或 1203 的发布流程先产出。镜像地址为空且没给 `--engine-dir` 时，报错并给出三条可执行的选择：`--engine-dir`、`--mirror`、`--rebuild`。下载先取包清单，再流式写临时文件，按清单校验 SHA-256，失败删除临时文件，成功才原子改名进缓存；不实现断点续传，重复下载从头开始。
3. `--engine-dir` / `WEB0_ENGINE_DIR`：直接校验目录里的产物与 `engine_meta.nt`，不进网络，也不复制；校验失败列出缺的文件。
4. 源码重编（`rebuild.rs`）：按 `WEB0_SRC_DIR` 或从当前目录向上找到含 `script/build.js` 的仓库根；调用 `bun script/build.js --features <特性列表> web0:web0_engine`（`static` 模式换成 `web0:web0_engine_static`），由 `script/lib/build.js` 固定使用 `engine/src/third_party/ninja/ninja`，避免 `.ninja_log` v6/v7 混用导致全量重编。重编是维护者路径，需要 Bun 与源码树；缺 Bun 时明确报错，不静默退回预构建。成功后在缓存里登记产物与 `build_key`。
5. `pack`：把指定缓存目录打成 `<ver>-<triple>-<mode>-<build_key>.tar.zst` 与同名 `.sha256`；解包再校验一次才算成功。包内相对路径与缓存布局一致，`tar` 不含绝对路径、不含时间戳以外的宿主信息。
6. 只依赖 `web0_cfg` 的公开模块：`Target`、`Manifest`、`build_key` 从 `web0_cfg` 取；HTTP 用轻量同步客户端，压缩用 `zstd`，归档用 `tar`，全部通过 `cargo add` 添加。错误集中在 `error.rs`，用 `thiserror`，透明转发依赖错误。
7. 不做图形进度条；下载与重编只打印一行开始、一行结束与失败原因。退出码常量化：0 成功，2 参数，3 缓存缺件，4 下载/校验，5 重编，6 打包。

## 三、测试

- `cargo test -p web0_engine`：
  - 本地 `std::net::TcpListener` 起 mock 镜像，测清单与包的下载、SHA-256 成功、篡改拒绝并删除残片、404。
  - `--engine-dir` 指向夹具目录，成功挂载；缺一个文件时错误列出文件名。
  - `pack` 打包再解包，逐文件 SHA-256 一致；包内路径无 `..` 与绝对路径。
  - `rebuild` 用 PATH 上的假 `bun` 验证命令、特性列表与目标名，不真编；缺 Bun 时返回 5 而不是 panic。
- `cargo test -p web0_cfg` 保持全绿（`Manifest`/`build_key` 未被改坏）。
- `./sh/clippy.sh` 零警告。

## 四、相对参考路径

- ./script/build.js
- ./script/lib/build.js
- ./script/lib/gnRun.js
- ./crate/tool/cfg/src/lib.rs
- ./crate/tool/cfg/src/build_key.rs
- ./crate/tool/cfg/src/manifest.rs

## 五、验收标准与执行命令

- `cargo test -p web0_engine` 全绿，`./sh/clippy.sh` 零警告。
- 本机 mock 镜像用例覆盖下载、校验、篡改、`--engine-dir`、`pack` 往返；不依赖网络。
- 真镜像与 `rebuild` 的端到端是人工步骤：在 1401 归档、`web0:web0_engine` 目标存在后，用本机源码树跑一次 `--rebuild`，产物进缓存并能被 1405 复用。

### 甄别记录（2026-12-12）

- 分类 **A**：纯 Rust 包，测试用 mock 镜像与假 `bun`，不重编引擎、不需要其它平台；与 1401 的联调（真实产物名、`link_flag.json`）在 1401 归档后做。
- 前提核对：`crate/tool/engine` 不存在，属本卡新增；`crate/tool/cfg` 已有 `Manifest`、`Target`、`build_key`，直接依赖；`script/build.js` 支持位置参数指定 ninja 目标，并固定树内 ninja，正好可做 `rebuild` 的桥；`script/gnGen.js` 是 Bun 脚本，Rust 不能直接调用，改成调用 `script/build.js`；卡里「默认官方发布源」不成立，目前没有任何引擎分发包发布源，必须先 `pack` 或 `--engine-dir`；`./todo.md` 不是本卡的规范文件，从参考列表删掉。
- 依赖现状：1402 已归档；1401 未完成，`web0:web0_engine`/`web0_engine_static` 目标还不存在，所以真实 `rebuild` 与产物名核对要等 1401；缓存、镜像、`pack` 与 mock 测试可以先做。
- 修订：删掉默认官方源、断点续传与进度条；明确 `rebuild` 需要 Bun 与源码树（维护者路径，不是应用开发者路径）；补上 `engine_meta.nt` 字段与原子改名；验收只保留 `cargo test` 与明确的人工端到端。
- 顺序：先做 `cache`/`fetch`/`mirror`/`pack` 与夹具测试（本机），`rebuild` 的命令编排用假 `bun` 测；1401 归档后再跑真实重编并定稿缓存里的产物名。
