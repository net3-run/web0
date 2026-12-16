# 1807 Rust SDK feature 边界裁剪与 tray/sysinfo 复杂度清理

目标包: `crate/sdk/plugin`, `crate/builtin/tray`, `app/sysinfo`, `crate/dev/plugin_example`
目标文件: `crate/sdk/plugin/Cargo.toml`, `crate/sdk/plugin/src/lib.rs`, `crate/sdk/plugin/src/host.rs`, `crate/builtin/tray/Cargo.toml`, `crate/builtin/tray/src/model.rs`, `app/sysinfo/Cargo.toml`, `app/sysinfo/src/bind.rs`, `crate/dev/plugin_example/Cargo.toml`
前置依赖: 1801, 1803

## 一、闭环目标

对标 `napi-rs` 的 `sys`/`napi` 分层，裁剪 `web0_plugin` 的编译面，并清掉 `tray` 与 `sysinfo` 中仍存在的 $O(N)$ 表扫描：

1. 给 `web0_plugin` 增加 `host` feature，纯计算/采集插件不编译窗口、事件与 UI 宿主代码。
2. `crate/builtin/tray/src/model.rs` 的 `TRAY_LI` 从 `Vec<(u64, Weak<Core>)>` 线性扫描改 $O(1)$。
3. `app/sysinfo/src/bind.rs` 的 `WATCH_LI` 从 `BTreeMap` 改 $O(1)$ 哈希表。

## 二、核心设计与规范要求

1. **`web0_plugin` 的 `host` feature**
   - `crate/sdk/plugin/Cargo.toml` 新增 `[features] host = []`，`default = ["host"]`：库文档（`lib.rs` 的 `Env::create_window`/`Env::run_on_ui` 示例是 doctest）与既有用户默认行为不变。
   - `lib.rs` 的 `pub mod host;` 与 `pub use host::{…}` 加 `#[cfg(feature = "host")]`。
   - `app/sysinfo/Cargo.toml` 与 `crate/dev/plugin_example/Cargo.toml` 的 `web0_plugin` 依赖加 `default-features = false`（`plugin_example` 保留 `features = ["fast_count"]`）；`crate/builtin/tray` 用默认特性。
   - `crate/sdk/plugin_test_host` 实现整张宿主表（含窗口），依赖写 `features = ["host"]`，不依赖默认特性。
   - `crate/sdk/plugin/tests/value.rs` 用到 `Env::create_window`/`Env::window`，`Cargo.toml` 加 `[[test]] name = "value"` + `required-features = ["host"]`，否则 `--no-default-features` 下测试无法编译。
2. **`tray` 的 `TRAY_LI` 降为 $O(1)$**
   - 现状：`static TRAY_LI: Mutex<Vec<(u64, Weak<Core>)>>`，`tray_new` 每次 `retain` 全表、`tray_rm` 每次 `retain`、`core_of` 每次 `position`。
   - 改为 `parking_lot::Mutex<ihash::HashMap<u64, Weak<Core>>>`：`core_of` 一次 `get` + `upgrade`（失败即 `remove`），`tray_rm` 一次 `remove`，`tray_new` 一次 `insert`。
   - 失效弱引用不再全表清扫：`tray_new` 里只按游标清掉 1 个（`HashMap` 迭代的下一个）失效项，均摊 O(1)，表规模不随时间增长。`crate/builtin/tray/Cargo.toml` 加 `ihash`。
3. **`sysinfo` 的 `WATCH_LI`**
   - `static WATCH_LI: Mutex<BTreeMap<u64, Watch>>` 改 `parking_lot::Mutex<ihash::HashMap<u64, Watch>>`（键是自增 `u64`，从不需要有序遍历）；`app/sysinfo/Cargo.toml` 加 `ihash`。`SAMPLER`/`ROUND` 已是 `parking_lot::Mutex`，不动。

## 三、测试

- `cargo build -p web0_app_sysinfo --no-default-features` 后 `cargo tree -p web0_app_sysinfo | grep web0_plugin` 仍成立，且 `host` 不在特性列表：用一个只依赖 `web0_plugin` 的纯计算插件（`crate/dev/plugin_example`）证明 `--no-default-features` 能编译出 cdylib。
- `cargo test -p web0_plugin`（默认特性）与 `cargo test -p web0_plugin --no-default-features` 均通过（后者跳过 `tests/value.rs`）。
- `crate/builtin/tray`：多次 `create`/`rm`/已删 id 的 `core_of`，断言表规模不随创建次数增长。
- `app/sysinfo`：`watch` 注册/更新/注销与并发读写。

## 四、相对参考路径

- `./crate/sdk/plugin/Cargo.toml`
- `./crate/sdk/plugin/src/lib.rs`
- `./crate/sdk/plugin/src/host.rs`
- `./crate/builtin/tray/src/model.rs`
- `./crate/builtin/tray/Cargo.toml`
- `./app/sysinfo/src/bind.rs`
- `./app/sysinfo/Cargo.toml`

## 五、验收标准与执行命令

- `grep -n '^host = \[\]' crate/sdk/plugin/Cargo.toml` 有输出；`grep -n 'cfg(feature = "host")' crate/sdk/plugin/src/lib.rs` 覆盖 `pub mod host` 与 `pub use host`。
- `grep -n 'Vec<(u64, Weak<Core>)>' crate/builtin/tray/src/model.rs` 无输出；`grep -n 'BTreeMap' app/sysinfo/src/bind.rs` 无输出。
- 命令：`cargo build -p web0_app_sysinfo --no-default-features`、`cargo build -p web0_plugin_example --no-default-features`、`cargo test -p web0_plugin -p web0_plugin_tray -p web0_app_sysinfo`、`./test.sh`、`./sh/clippy.sh`。

### 甄别记录（2026-12-13）

- 分类 **A**：纯 Rust 依赖与容器改动，`cargo` 即可验证（tray 的 `mac.rs` 在本机 macOS 编译，但本卡不改它）。
- 核验成立：`crate/sdk/plugin/Cargo.toml` 只有 `fast_count` feature，`lib.rs` 的 `pub mod host;` 无 `cfg`；`app/sysinfo` 与 `crate/dev/plugin_example` 都用默认特性依赖 `web0_plugin`。
- 核验成立：`tray/src/model.rs` 的 `TRAY_LI: Mutex<Vec<(u64, Weak<Core>)>>` 与 `tray_new`/`tray_rm` 的 `retain`、`core_of` 的 `position`。
- 核验成立：`app/sysinfo/src/bind.rs` 的 `WATCH_LI: Mutex<BTreeMap<u64, Watch>>`(`:727`)。
- **删除**：审计要求 `tray/src/model.rs` 与 `app/sysinfo/src/bind.rs` 把 `std::sync::Mutex` 换 `parking_lot::Mutex` 并删 poison 防御——两处现在**已经是** `parking_lot`（`model.rs` 的 `use parking_lot::{Mutex, MutexGuard}`、`bind.rs:17`），全仓 `grep 'unwrap_or_else(|e| e.into_inner())'` 在这两个 crate 里是 0 处。这条已过时，删除。
- **删除**：审计要求“审计 `bind.rs` 13 处 `.clone()`，改为引用或 `Arc` 共享字段”。这 13 处是 `info_of`/`disk_of`/`net_of`/`temperature_of`/进程行把 `sampler::Sample`（`Arc<Sample>` 持有）里的 `String` 拷成给 JS 的 DTO 字段，改成借用要把 DTO 的 `String` 全换成 `&'a str` 并把生命周期穿到 `with_round` 的闭包里——那正是 `2008`/`2104` 要重写 `bind.rs`/`sampler.rs` 的区域，本卡不抢；只保留 `WATCH_LI` 的表结构。
- **删除**：审计第 4 条“审计 `crate/tool/{cfg,engine,icon}` 与 `crate/dev/cdp` 的 `unwrap_or`、历史配置兼容与死代码”。`crate/tool/cfg/src/table.rs` 是 `bun script/gnGen.js --gen` 生成的（文件头写着 “do not edit”）；`crate/dev/cdp/src/conn.rs` 的 `unwrap_or` 是 CDP 消息里 `result`/`params`/`error` 字段可能缺省的协议默认值，不是吞错；`engine/src/cache.rs`、`icon/src/svg.rs`、`cdp/src/conn.rs` 分别由 `2103`、`2201`、`2007` 重写。整条删除，不保留空审计。
- 改写：审计说 `default = []`、只有 `tray` 显式开 `host`。`lib.rs` 的窗口与 `run_on_ui` 示例是 doctest，`default = []` 会让 `cargo test --doc` 直接失败；改为 `default = ["host"]` + 纯计算插件显式 `default-features = false`，编译面收益（sysinfo/plugin_example）不变。
- 新增：`tests/value.rs` 必须 `required-features = ["host"]`，否则 `--no-default-features` 的测试目标编不过——审计没提。
- 改写：审计说 `tray_rm` 后“失效弱引用在访问/删除时原地 O(1) 清理”，但没人访问的失效项会永久留在表里（原实现靠 `tray_new` 的全表 `retain`）；本卡用“每次 `tray_new` 清一个”的游标清扫补上这条，否则表会随创建次数单调增长。
- 行号改符号：`model.rs:171-205` → `TRAY_LI`/`tray_new`/`tray_rm`/`core_of`；`bind.rs:268-285,727-736` → `SAMPLER`/`ROUND`/`WATCH_LI`；`bind.rs:342-487` 的 `.clone()` → `info_of`/`disk_of`/`net_of`/`temperature_of`。
- 文件重叠（先后）：本卡改 `crate/sdk/plugin/Cargo.toml` 与 `lib.rs`，晚于 `1803`（同一 `Cargo.toml` 加 `parking_lot`）、早于 `2202`（`Cargo.toml` 加 `fearless_simd`）；`lib.rs` 的 feature 门与 `1806`（`host.rs` → `host/` 目录）互不冲突（都在 `pub mod host;` 这一行）；`bind.rs` 与 `2008` 同文件，本卡先做、2008 重写；`tray/src/model.rs` 与 `2101`（`mac.rs`/`lib.rs`）不同文件。
