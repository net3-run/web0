# 1807 Rust SDK feature 边界裁剪与 tray/sysinfo/tool 复杂度和防御代码清理

目标包: `crate/sdk/plugin`, `crate/builtin/tray`, `app/sysinfo`, `crate/tool/cfg`, `crate/tool/engine`, `crate/tool/icon`, `crate/dev/cdp`
目标文件: `crate/sdk/plugin/Cargo.toml`, `crate/sdk/plugin/src/lib.rs`, `crate/builtin/tray/src/model.rs`, `crate/builtin/tray/src/mac.rs`, `app/sysinfo/src/bind.rs`, `app/sysinfo/src/sampler.rs`, `crate/tool/cfg/src/table.rs`, `crate/tool/engine/src/cache.rs`, `crate/tool/icon/src/svg.rs`, `crate/dev/cdp/src/conn.rs`
前置依赖: 1801, 1803

## 一、闭环目标

对标 `napi-rs`（`sys` / `napi` / `macro` / `backend` 分层）与 `deno_core` 的按需编译边界，裁剪 `web0_plugin` 的编译面，并集中清理 `tray`、`sysinfo`、`tool/*` 与 `cdp` 中的高复杂度线性查找、多余克隆和防御式毒化锁回退：

1. 为 `web0_plugin` 增加 `host` feature（或拆分独立 `web0_host` crate），使纯计算/采集插件（如 `app/sysinfo`、`crate/dev/plugin_example`）无需编译窗口选项、事件流与宿主 UI 服务代码。
2. 清理 `crate/builtin/tray/src/model.rs` 的 $O(N)$ `Vec<(u64, Weak<Core>)>` 线性扫描与 `std::sync::Mutex` poison 防御分支。
3. 优化 `app/sysinfo/src/bind.rs` 的锁竞争、`BTreeMap` 查表与 13 处冗余 `.clone()`。
4. 清理 `crate/tool/{cfg,engine,icon}` 与 `crate/dev/cdp` 中的冗余防御回退与重复工具代码。

## 二、核心设计与规范要求

1. **`web0_plugin` 编译边界裁剪（按需启用宿主窗口能力）**
   - 在 `crate/sdk/plugin/Cargo.toml` 中将窗口/事件/UI 宿主模块置于 `host` feature 之下（`default = []`，仅 `crate/builtin/tray` 等需要窗口/UI 宿主能力的插件显式开启 `features = ["host"]`）。
   - 纯计算插件（`app/sysinfo`、`crate/dev/plugin_example`）仅依赖精简后的 V8 值/缓冲/异步/宏核心，缩短编译时间并减小插件 cdylib 产物体积。
2. **`crate/builtin/tray/src/model.rs` 复杂度与锁清理**
   - `model.rs:171-205`：当前 `TRAY_LI: Mutex<Vec<(u64, Weak<Core>)>>` 每次 `core_of`/`tray_rm` 均做 $O(N)$ 线性遍历与 `.retain(...)`，并存在 6 处 `unwrap_or` 毒化锁防御。
   - 改为 `parking_lot::Mutex` + 紧凑哈希/槽位表（按 `id` 直接 $O(1)$ 存取），删掉全部 `std::sync::Mutex` poison 恢复代码，失效弱引用在访问/删除时原地 O(1) 清理。
3. **`app/sysinfo/src/bind.rs` 消除冗余克隆与毒化锁**
   - `bind.rs:268-285,727-736`：`SAMPLER`、`ROUND`、`WATCH_LI` 从 `std::sync::Mutex` 切换为 `parking_lot::Mutex`（消除毒化防御分支），`WATCH_LI` 从 `BTreeMap` 改为紧凑哈希表或自由链表槽位表。
   - 审计 `bind.rs` 中 13 处 `.clone()`：对只读采样快照通过引用或 `Arc` 共享字段传递，消除高频 `watch` 推送时的无谓堆拷贝。
4. **`crate/tool/{cfg,engine,icon}` 与 `crate/dev/cdp` 去防御式回退与死代码清理**
   - 逐一审计 `cfg/src/table.rs`、`engine/src/cache.rs`、`icon/src/svg.rs`、`cdp/src/conn.rs` 中的 `unwrap_or` 静默吞错、历史配置字段兼容分支与未调用辅助函数，改为显式错误传播或直接删除死代码。

## 三、测试

- 验证 `crate/sdk/plugin` 在 `--no-default-features` 与 `--features host` 两种组合下均能无 warning 编译并通过全部单测。
- 运行 `crate/builtin/tray`、`app/sysinfo`、`crate/tool/*` 与 `crate/dev/cdp` 全部测试。

## 四、相对参考路径

- `crate/sdk/plugin/Cargo.toml`
- `crate/sdk/plugin/src/lib.rs`
- `crate/builtin/tray/src/model.rs`
- `app/sysinfo/src/bind.rs`
- `crate/tool/cfg/src/table.rs`
- `crate/tool/engine/src/cache.rs`
- `crate/tool/icon/src/svg.rs`
- `crate/dev/cdp/src/conn.rs`

## 五、验收标准与执行命令

- `app/sysinfo` 与 `crate/dev/plugin_example` 编译不再引入窗口宿主模块。
- `tray` 与 `sysinfo` 零 `std::sync::Mutex` poison 防御代码、`tray` 查表复杂度 $O(1)$。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
