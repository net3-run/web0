# 2101 托盘移除 macOS NSTimer 轮询与参考应用去心跳轮询

目标包: `crate/builtin/tray`, `app/pet`
目标文件: `crate/builtin/tray/src/mac.rs`, `crate/builtin/tray/src/lib.rs`, `crate/builtin/tray/src/model.rs`, `app/pet/pet.js`
前置依赖: 1807

## 一、闭环目标

清掉 `web0:tray` macOS 实现与桌面宠物里的 4Hz 轮询：

1. `crate/builtin/tray/src/mac.rs` 在任意图标存活期间于主 RunLoop 常驻 `SWEEP_AFTER_SECONDS = 0.25` 的 `NSTimer`（`SweepTarget` + `Registry::sweep_start`），每 250ms 遍历 `icon_li` 升级 `Weak<Core>` 清理被 GC 的图标；菜单栏常驻应用整个生命周期 4Hz 唤醒主线程，破坏 App Nap，移除延迟最高 250ms。
2. `Registry::with_icon` 与 `icon_rm` 对 `Vec<UiTray>` 线性遍历并逐项 `Weak::upgrade()` + `Arc::ptr_eq`。
3. `app/pet/pet.js` 用 `setInterval(..., HEARTBEAT_MS = 250)` 向 settings 页广播状态。

## 二、核心设计与规范要求

1. **`Tray::drop` 事件驱动移除，删除 `NSTimer` 与 `SweepTarget`**
   - `crate/builtin/tray/src/lib.rs` 的 `Drop for Tray` 在 `rm()`、GC、上下文关闭三条路径都触发；`Core` 增加 `removed: AtomicBool`，`rm()` 与 `Tray::drop` 用 `removed.swap(true, Ordering::AcqRel)` 保证原生移除至多一次。
   - `Tray::drop` 在 `removed` 未置位时用 `dispatch_async_f(dispatch_get_main_queue(), ...)` 把 `id` 投递到主队列执行 `icon_rm_by_id(id)`；上下文销毁后投递同样安全，不依赖 V8。
   - 删除 `mac.rs` 的 `SWEEP_AFTER_SECONDS`、`SweepTarget`、`Registry::timer`、`sweep`、`sweep_start`、`sweep_stop`。
2. **`Registry` 按 `id: u64` 索引**
   - `UiTray` 保存 `id: u64`（与 `Tray.id` 一致），`Registry` 用 `HashMap<u64, UiTray>`；`icon_image_set`/`icon_menu_set`/`icon_rm_by_id` 均 O(1)，不再遍历升级 `Weak<Core>`。
   - `crate/builtin/tray/src/model.rs` 的 `TRAY_LI: Mutex<Vec<(u64, Weak<Core>)>>` 归 1807 先扁平化；本卡只改 `Registry`，不重复改 `TRAY_LI`。
3. **`app/pet/pet.js` 状态变更推送**
   - 删除 `HEARTBEAT_MS` 与 `setInterval`；封装 `emitStatus()`，在 `setPassthrough`、`feed` 状态变化及收到 settings 页初始 `hello` 时单次广播。

## 三、测试

- `crate/builtin/tray`：创建托盘后不调 `rm()` 直接释放 `Tray`，状态栏图标在主队列一次投递内移除；主 RunLoop 无 `Web0TraySweep` 定时器；`rm()` 与 `Drop` 并发时 `removed` 原子幂等。
- `app/pet`：settings 窗口打开即看到同步状态，无周期性 `BroadcastChannel` 心跳。

## 四、相对参考路径

- `crate/builtin/tray/src/mac.rs`
- `crate/builtin/tray/src/lib.rs`
- `crate/builtin/tray/src/model.rs`
- `app/pet/pet.js`
- `app/pet/settings.js`

## 五、验收标准与执行命令

- `mac.rs` 无 `NSTimer`、`SweepTarget`、`SWEEP_AFTER_SECONDS`；`Registry` 是 `HashMap<u64, UiTray>`。
- `app/pet/pet.js` 无 `setInterval`/`HEARTBEAT_MS`。
- 执行 `cargo test -p web0_plugin_tray`、`./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：macOS 上 `cargo test -p web0_plugin_tray` 可验）。

- 前提核对：`crate/builtin/tray/src/mac.rs` 仍有 `SWEEP_AFTER_SECONDS: f64 = 0.25`、`struct SweepTarget`、`Registry { icon_li: Vec<UiTray>, timer: Option<Retained<NSTimer>> }`、`Registry::sweep_start` 的 `NSTimer::scheduledTimerWithTimeInterval_target_selector_userInfo_repeats`；`with_icon`/`sweep` 逐项 `core.upgrade()`。`app/pet/pet.js` 仍有 `HEARTBEAT_MS = 250` 与 `setInterval`。
- 已修：行号（L35/L118–143/L192–228、L177–187/L355–366、L174–180、lib.rs L64–71）改为 `SweepTarget`/`Registry::sweep_start`/`Registry::with_icon`/`Tray::drop`/`HEARTBEAT_MS` 符号；明确 1307 只是让 registry 持有原生对象，没有去掉 4Hz timer。
- 排序：1807 先改 `model.rs` 的 `TRAY_LI`，本卡再改 `mac.rs` 的 `Registry`；两处表不是同一张，但 `Tray::drop` → `tray_rm` → `core_of` 会读 `TRAY_LI`，先 1807 可少改一次。
- 结论：保留，A 类。
