# 1404 引擎缓存、镜像下载与源码重编（web0_engine）

目标包: web0_engine
目标文件: ./crate/tool/engine/Cargo.toml, ./crate/tool/engine/src/lib.rs, ./crate/tool/engine/src/cache.rs, ./crate/tool/engine/src/fetch.rs, ./crate/tool/engine/src/rebuild.rs
前置依赖: 1401, 1402

## 一、闭环目标

统一打通脚手架三模式下的引擎供给链路：`dylib`/`static` 模式支持本地缓存、可配远端镜像（AtomGit/GitHub Release）自动拉取与 SHA-256 校验、以及 `--engine-dir` 挂载本机目录；`rebuild` 模式自动驱动 `web0` 内核源码树按 `web0.nt` 中的原子特性裁剪重编；同时提供 `pack` 能力把自编内核打成可分享复用的标准引擎包。

## 二、核心设计与规范要求

1. 确定性缓存布局（遵循无复数规范）：
   - 默认根目录 `~/.cache/web0/engine/`（支持 `WEB0_CACHE_DIR` 覆盖），路径结构：`<ver>/<target_triple>/<link_mode>/<build_key>/`（内含 `libweb0_engine.*` 或 `libweb0_engine_static.a` + `link_flag.json`、资源 `pak`/`icudtl.dat`/`v8_context_snapshot.bin`、`web0_engine.h`、`engine_meta.nt`）。
2. 预构建下载与镜像机制（`fetch.rs`）：
   - 支持配置与 `--mirror` 覆盖远端 Release 基址（默认官方发布源，支持国内镜像源）；
   - 拉取包清单与 `.tar.zst` 后强制校验 SHA-256 摘要，校验失败立即删除残片；流式解压复用缓冲区，支持断点或进度显示。
   - 若用户传入 `--engine-dir <路径>`（或环境变量 `WEB0_ENGINE_DIR`），直接校验并挂载该目录下的引擎产物，零网络依赖。
3. 源码裁剪重编桥接（`rebuild.rs`）：
   - 当 `web0.nt` 为 `link_mode: rebuild` 或命令行显式传入 `--rebuild` 时，定位本地 `web0` 内核源码树（环境变量 `WEB0_SRC_DIR` 或向上发现仓库）：
   - 校验特性组合与 `build_key`，调用 `script/gnGen.js`（或直接生成 `args.gn` + `gn gen`）并固定使用 `engine/src/third_party/ninja/ninja`（严禁混用 PATH 上的 ninja，避免 `.ninja_log` v6/v7 冲突触发全量重编）编译 `web0:web0_engine` 或 `web0:web0_engine_static`；
   - 编译完成后自动整理写入本地缓存，使同一裁剪配置在后续项目可直接作为 `dylib`/`static` 秒级复用。
4. 标准引擎打包（`pack`）：
   - 将指定 `<build_key>` 下的编译产物打包为标准 `.tar.zst` 并输出 `.sha256` 清单，供团队内网分发或上传 Release（复用 1203 梳理的五平台精简依赖口径）。

## 三、测试

- `cargo test -p web0_engine`：构造临时本地 HTTP mock 服务与夹具引擎目录，测通拉取、SHA-256 校验成功与篡改拒绝、`--engine-dir` 挂载、以及 `pack` 打包再解包校验全流程（`rebuild` 调度在 mock 命令下验证参数与 ninja 路径拼装）。

## 四、相对参考路径

- `./script/gnGen.js`
- `./script/build.js`
- `./todo.md`

## 五、验收标准与执行命令

- `cargo test -p web0_engine` 全绿，`./sh/clippy.sh` 零警告。
