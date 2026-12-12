# 2101 托盘彻底移除 macOS 250ms NSTimer 轮询与参考应用去心跳轮询

目标包: `crate/builtin/tray`, `app/pet`
目标文件: `crate/builtin/tray/src/mac.rs`, `crate/builtin/tray/src/lib.rs`, `app/pet/pet.js`
前置依赖: 1807

## 一、闭环目标

彻底清除 `web0:tray` macOS 实现与桌面宠物参考应用中残留的 4Hz 定时轮询：

1. **macOS 状态栏托盘常驻 250ms `NSTimer` 轮询**：当前 `crate/builtin/tray/src/mac.rs`（L35、L118–143、L192–228）在任意托盘图标存活期间于主 RunLoop 常驻一个 `SWEEP_AFTER_SECONDS = 0.25` 的重复 `NSTimer`（及专用 `SweepTarget` ObjC 类），每 250ms 唤醒主线程遍历 `icon_li` 检查 `Weak<Core>::upgrade()` 以清理未显式调用 `rm()` 而被 V8 GC 回收的托盘图标。对于菜单栏常驻应用，这等于进程整个生命周期持续 4Hz 唤醒主线程，破坏 macOS App Nap 并引入最高 250ms 的移除延迟。
2. **托盘注册表线性扫描与多余 `Weak::upgrade()`**：`Registry::with_icon`（L177–187）与 `icon_rm`（L355–366）每次操作都对 `Vec<UiTray>` 线性遍历并逐项 `Weak::upgrade()` + `Arc::ptr_eq`。
3. **`app/pet/pet.js` 250ms `BroadcastChannel` 心跳轮询**：`app/pet/pet.js`（L174–180）使用 `setInterval(..., 250)` 持续向 `settings` 页广播状态，而非在状态变更与对端握手时事件推送。

## 二、核心设计与规范要求

1. **`Tray::drop` 事件驱动移除，彻底删除 `NSTimer` 与 `SweepTarget`**
   - `crate/builtin/tray/src/lib.rs`（L64–71）的 `Drop for Tray` 在 `rm()`、V8 GC 回收或上下文关闭三种退出路径下均确定性触发。
   - 在 `Core` 中增加 `removed: AtomicBool`，`rm()` 与 `Tray::drop` 均通过 `removed.swap(true, Ordering::AcqRel)` 保证至多执行一次原生移除。
   - `Tray::drop` 在 `removed` 尚未置位时，不再依赖 250ms 定时器，而是通过 `dispatch_async_f(dispatch_get_main_queue(), ...)`（macOS GCD 底层 C 函数，无 V8/宿主依赖、上下文销毁后同样安全）将 `id: u64` 直接投递到主队列执行 `icon_rm_by_id(id)`。
   - 完整删除 `mac.rs` 中的 `SWEEP_AFTER_SECONDS`、`SweepTarget` 类定义、`Registry::timer`、`sweep`、`sweep_start` 与 `sweep_stop`。
2. **`Registry` 按 `id: u64` 索引，消除 `Weak::upgrade()` 扫描**
   - `UiTray` 直接保存 `id: u64`（与 `Tray.id` 一致），`Registry` 改用 `HashMap<u64, UiTray>`（或按 `id` 定位 + `swap_remove`），`icon_image_set` / `icon_menu_set` / `icon_rm_by_id` 均为 $O(1)$ 查找，不再遍历升级 `Weak<Core>`。
3. **`app/pet/pet.js` 改为状态变更事件推送**
   - 删除 `HEARTBEAT_MS` 与 `setInterval` 心跳；封装 `emitStatus()` 在 `setPassthrough`、`feed` 状态变化及收到 `settings` 页初始 `hello` 消息时单次广播状态。

## 三、测试

- `crate/builtin/tray` 集成测试覆盖：创建托盘后不调 `rm()` 直接释放 `Tray` 触发 GC，验证状态栏图标在主队列单次投递内立即移除，且进程主 RunLoop 无 `Web0TraySweep` 定时器注册。
- 并发调用 `rm()` 与 `Drop` 验证 `removed` 原子幂等，无双重移除或悬空指针。
- `app/pet` 自测验证 `settings` 窗口打开后立即可见同步状态且无周期性 `BroadcastChannel` 心跳。

## 四、相对参考路径

- `crate/builtin/tray/src/mac.rs`
- `crate/builtin/tray/src/lib.rs`
- `crate/builtin/tray/src/model.rs`
- `app/pet/pet.js`
- `app/pet/settings.js`

## 五、验收标准与执行命令

- `crate/builtin/tray/src/mac.rs` 中不存在 `NSTimer`、`SweepTarget` 与任何周期轮询逻辑。
- `app/pet/pet.js` 中不存在 `setInterval` 心跳轮询。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全部通过。
