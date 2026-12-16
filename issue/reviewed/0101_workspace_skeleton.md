# 0101 工作区三层骨架与特性表

目标包: 根工作区, blink-sys, blink-view, tauri-runtime-blink
目标文件: ./Cargo.toml, ./crate/blink_sys/Cargo.toml, ./crate/blink_sys/src/lib.rs, ./crate/blink_view/Cargo.toml, ./crate/blink_view/src/lib.rs, ./crate/blink_view/src/error.rs, ./crate/tauri_runtime_blink/Cargo.toml, ./crate/tauri_runtime_blink/src/lib.rs
前置依赖: 无

## 一、闭环目标

建好 `blink-sys` → `blink-view` → `tauri-runtime-blink` 三层工作区骨架。三个包声明 `issue/index.md` 第四节的全部原子特性与预设，默认全关。骨架阶段没有引擎可链接，各包只放占位与错误定义；`cargo check` 在默认、三个预设、`dynamic` 与 `--all-features` 下全部通过，iOS 上的非法组合被编译期拦截。

## 二、核心设计与规范要求

1. 根 `Cargo.toml` 的 `members` 加入三个包，保持 `edition = "2024"` 与 `panic = "immediate-abort"`。
2. 三个包的 `[features]` 图完全同构：特性名与 `issue/index.md` 的特性表、预设表逐项对应，蕴含关系一致。
   - 链接模式：`static` 默认开启；`dynamic` 与 `static` 同开时 `dynamic` 优先，这样 `--features dynamic` 才能切换默认的静态链接。
   - 预设不含 `jit`。Cargo 特性无法按目标平台条件启用，iOS 又禁止 `jit`，所以 `jit` 只能显式开启。
   - 依赖随第一次真实使用才引入：`blink-view` 依赖 `blink-sys` 由 0302 落地，`tauri-runtime-blink` 依赖 `blink-view` 由 0303 落地。Cargo 的 `unused_dependencies` 在 nightly 上默认告警，声明了却不用的依赖过不了 `./sh/clippy.sh`。依赖一旦存在，每个特性必须转发为 `<下层包名>/<特性名>`，否则特性到不了 `blink-sys/build.rs`。
3. `blink-sys` 与 `tauri-runtime-blink` 加编译期守卫：`target_os = "ios"` 且开启 `jit` 或 `dynamic` 时 `compile_error!`，报错说明原因。
4. `blink-view` 定义 `Error` 与 `Result`（`thiserror`），枚举只放已确定的状态码变体，后续卡片按需扩展。
5. 严格遵守 `./skill/rust.md`：依赖用 `cargo add` 添加，目录与文件不用英文复数，注释用英文，不提交 `#[allow]`。

## 三、测试

- `tool/featureMatrixCheck.js --build` 跑 `cargo check` 矩阵：默认、`--no-default-features`、三个预设、`dynamic`、`preset-minimal,dynamic,jit`、`--all-features`；在 macOS 上另跑 `--target aarch64-apple-ios-sim --features jit` 与 `--features dynamic`，断言触发 `compile_error!`。
- 骨架没有 Rust 逻辑，不写运行期测试。`./test.sh` 以 `--no-tests=pass` 通过空测试集，与 `cargo test` 的行为一致。

## 四、相对参考路径

- `../git/tauri-runtime-verso/Cargo.toml:1`
- `../git/tauri/crates/tauri-runtime/Cargo.toml:1`

## 五、验收标准与执行命令

- `cargo check --workspace --no-default-features`、`cargo check --workspace --features preset-full`、`./sh/clippy.sh`、`./test.sh` 全绿。
