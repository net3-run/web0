# 1708 Rust SDK 公共面收敛

目标包: web0_plugin
目标文件: ./crate/sdk/plugin/src/lib.rs, ./crate/sdk/plugin/src/host.rs, ./crate/sdk/plugin/src/env.rs, ./crate/sdk/plugin/src/error.rs, ./crate/sdk/plugin/src/function.rs, ./crate/sdk/plugin/Cargo.toml, ./crate/sdk/plugin/tests/value.rs, ./crate/sdk/plugin/tests/fn_li.rs, ./app/sysinfo/src/bind.rs, ./app/sysinfo/tests/bind.rs, ./crate/builtin/tray/src/model.rs, ./crate/dev/plugin_example/src/lib.rs
前置依赖: 1701

## 一、闭环目标

Rust SDK 只有一套公共路径、一个错误映射、一种窗口身份、一种订阅入口。`Env::x` 与自由函数 `x` 不再并存；`Window::on/off` 必须带 `Env`，`off` 不再静默吞错；窗口 id 是不透明 newtype，SDK 不暴露裸 `i64`；`HostError` 的 status→变体→文本只在一处，`thiserror` 依赖删除；`pub mod host` 与根部 `pub use host::*` 只留一套文档路径（宏需要的模块改 `#[doc(hidden)] pub`）。

## 二、核心设计与规范要求

1. 公共路径：`lib.rs` 的根 `pub use` 是唯一文档入口；`buffer`/`convert`/`env`/`error`/`function`/`handle`/`host`/`task` 模块改成 `#[doc(hidden)] pub mod`（derive 宏用 `::web0_plugin::raw`/`entry`/`async_`，这些保留 `#[doc(hidden)]`），不再同时出现在 `web0_plugin::host::Window` 与 `web0_plugin::Window`。`pub mod raw` 保留，但它只给宏和宿主测试用。
2. 双入口收敛：删除自由函数 `caller()`、`capabilities()`、`create_window()`、`run_on_ui()`、`window(id)`；只留 `Env::caller()`、`Env::capabilities()`、`Env::create_window()`、`Env::run_on_ui()`、`Env::window(id)`。`Window::on/off` 带 `Env`：`pub fn on<F>(self, env: &Env<'_>, kind_mask: u32, cb: F) -> Result<Subscription, JsError>`、`pub fn off(self, env: &Env<'_>, subscription: Subscription) -> Result<(), JsError>`；删除 `with_env` 的全局查找与 `off` 的 `let _ =`。
3. 不透明窗口身份：`pub struct WindowId(i64)`，字段私有，只提供 `WindowId::from_raw(i64)`（`#[doc(hidden)]`，宿主/测试）与 `WindowId::to_raw()`（内部）；`Window` 自身就是句柄，删除 `Window::id() -> i64`。`WindowOptions.parent`、`create_window` 返回值、`Env::window` 都用 `WindowId`。JS 的 `self` 返回 opaque handle，SDK 不再用裸整数对齐它；`Window` 加 `PartialEq/Eq` 供比较。
4. 错误映射一处：`HostError::of(status, code, message)` 是唯一 status→变体的映射，`text(message, fallback)` 是唯一默认文本；`of_status`/`of_result` 改成私有薄调用（或直接内联），`From<HostError> for JsError` 只在这里走 `Display` 与 `code()`。删除 `thiserror` 依赖，手写 `impl Display for HostError`（每个变体一行 `write!(f, "{message}")`，`Pending`/`Status` 特例）与 `impl std::error::Error`。`HostError::Pending` 只由 poll 内部使用，不作为对外错误文本。
5. 枚举映射：`Trust::abi`、`Nav::abi`、`Mode::abi`、`Shape::of/abi`、`ShowState::of/abi`、`WindowEventKind::of/abi`、`WindowCapabilities::of/bits` 各合并成一张 `const` 表，`of` 与 `abi` 从同一表生成；删除逐项 `match` 两遍。`WindowCapabilities` 增加 `bits()`，与 `of(bits)` 做逐位 round-trip。SDK 的 `sys::*` 常量仍是 ABI 权威，表只做映射。
6. `WindowOptions` 的 `Option<Mode>` 与 `Shape`/`Trust`/`Nav` 字段保留；`WindowChange` 与 `WindowOp` 的字段对应关系在 `Env::create_window`/`Window::set` 里走一个 `to_op` 函数，不再在两个地方逐字段拼。`Call<T>`/`RunOnUi` 的 `start` 错误路径统一用 `HostError::state()`。
7. 消息通道：SDK 目前只有 `JsChannel`（JS 函数通道），没有 host 消息通道（`on_host_msg`/`post_host`）；这是功能缺口，不在本卡补。`raw` 已有 `Channel*` 是 JS 函数通道，不混用。README 在 1709 的表驱动文档里写明这一点。
8. 删除清单：`lib.rs` 的重复根导出与公开模块文档路径；`host.rs` 的自由 `caller/capabilities/create_window/run_on_ui/window`；`Window::id`；`Window::on/off` 的 `with_env`；`thiserror`；`of_status`/`of_result` 的公开/重复文本；`Shape::of/abi` 等逐项双 `match`。

## 三、测试

- `cargo test -p web0_plugin -p web0_plugin_sys`：`value.rs`/`fn_li.rs` 的 fake host 改用 `Env::*`；`Window::on/off` 带 `Env` 后编译；`off` 的 `Err(State)` 能返回；`WindowId` 不透明后 `create_window`/`parent`/`Env::window` 全链路编译。
- 映射 round-trip：`Trust/Nav/Mode/ShowState/WindowEventKind/WindowCapabilities` 每个 ABI 常量 `abi -> of -> abi` 相等，未知值拒绝或按文档回退；`HostError::of` 每个 `sys::ERR_*` 变体与文本；`Display` 与 `JsError::from` 的 message/code 一致。
- 下游：`cargo test -p web0_app_sysinfo`、`cargo test -p web0_plugin_tray`、`cargo test -p web0_plugin_example` 编译通过；`./test.sh`、`./sh/clippy.sh`。
- 文档：`cargo doc -p web0_plugin --no-deps` 不出现重复路径；`missing_docs` 仍为零。

## 四、相对参考路径

- `./crate/sdk/plugin/src/lib.rs`
- `./crate/sdk/plugin/src/host.rs`
- `./crate/sdk/plugin/src/env.rs`
- `./crate/sdk/plugin/Cargo.toml`
- `./engine/src/v8/include/v8-function.h`

## 五、验收标准与执行命令

- SDK 只有根导出一套公共路径；自由函数与 `Env` 方法不再并存；`Window::on/off` 带 `Env`，`off` 返回 `Result`；`WindowId` 不透明，`Window::id` 删除。
- `HostError` 一个 status 映射、一个 `Display`；`thiserror` 从 `Cargo.toml` 删除；枚举映射各一张表并有 round-trip 测试。
- 命令：`cargo test -p web0_plugin -p web0_plugin_sys`、`cargo test -p web0_app_sysinfo`、`./test.sh`、`./sh/clippy.sh`、`cargo doc -p web0_plugin --no-deps`。
- 未做（明确转卡）：host 消息通道的 SDK 封装（`on_host_msg`/`post_host`）是功能缺口，不在本卡；`app/sysinfo` 的 `Cpu/CpuBuf`、`All/AllBuf` 重复 DTO 属 P15 应用 API，不并入本卡。

### 甄别记录

- 核验成立：`host.rs:1530/1540/1546/1558` 有自由 `caller/capabilities/create_window/run_on_ui`，`Env` 又有同名方法；`Window::on`（`:1509`）用全局 `with_env`，`off`（`:1518`）`let _ =` 静默；`Window::id`（`:1421`）返回裸 `i64`，JS `self` 返回 opaque handle；`lib.rs:342-352` 的 `pub mod` 与 `:357-367` 的根 `pub use` 是两套路径。
- 核验成立：`HostError` 在 `host.rs:646` 用 `thiserror`，`of`（`:754`）/`of_status`（`:794`）/`of_result`（`:800`）三处映射，`From<HostError> for JsError`（`:829`）再转一次文本；`thiserror` 在 `Cargo.toml:18` 只为它引入。
- 改写：审计说“HostError 三处 status→文本”。实际是 `of` 一张主映射 + `of_status`/`of_result` 两个薄包装 + `From<HostError>` 的 `to_string`；本卡保留 `of` 主映射，两个包装私有化，文本只由 `Display` 产生。
- 改写：审计说“SDK 消息通道缺失”。属实，但补 `on_host_msg`/`post_host` 是功能开发，不是公共面收敛；本卡只在文档/测试里标缺口，不新增 API。
- 删改：`app/sysinfo` 的 `Cpu/CpuBuf`、`All/AllBuf` 重复 DTO 核验属实（`app/sysinfo/src/bind.rs:169/182/202/229`），但属 P15 应用层 API；P17 不改，避免把内核重构扩成应用改版。
