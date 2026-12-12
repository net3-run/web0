# 1808 客户端 runtime.cc 与 window_mgr.cc 平行红黑树收敛及职责拆分

目标包: `embed/client`
目标文件: `embed/client/host/runtime.h`, `embed/client/host/runtime.cc`, `embed/client/host/module_loader.h`, `embed/client/window_mgr.h`, `embed/client/window_mgr.cc`, `embed/client/window.h`, `embed/client/window.cc`, `embed/client/browser_main_parts.h`, `embed/client/browser_main_parts.cc`
前置依赖: 1705, 1706, 1707, 1805

## 一、闭环目标

清理 `embed/client` 中大量“同一 ID 拆成多张平行 `std::map`”的数据结构反模式（缓存不友好、状态易漂移、单次操作多次 $O(\log N)$ 红黑树查找），拆分 1236 行的 `host/runtime.cc`，并清理内部不变量上的多余防御式判空回退。

## 二、核心设计与规范要求

1. **收敛 `host/runtime.h`（L202–211）的 4 张平行定时器红黑树并拆分 `runtime.cc`（1236 行）**
   - 当前 `timeout_li_`、`interval_li_`、`timeout_timer_li_`、`interval_timer_li_` 用 4 张平行 `std::map<int, ...>` 按同一 timer ID 分开存储，创建/触发/取消每次要查找 2 张红黑树且存在状态不同步风险。
   - 合并为单一 `absl::flat_hash_map<int, TimerEntry>`（`TimerEntry` 内联 `Call` 与 `std::variant<base::OneShotTimer, base::RepeatingTimer>` 或 `std::unique_ptr`），`plugin_li_` / `plugin_allow_li_` / `plugin_wait_li_` 与 `module_loader.h:104-107` 的 `cache_` / `evaluating_` 同步替换为 `absl::flat_hash_map` / `absl::flat_hash_set`。
   - 将 1236 行的 `embed/client/host/runtime.cc` 按职责拆分为主脚本隔离区启动/关闭（`runtime.cc`）与定时器/宿主全局内置函数（`runtime_timers.cc`），单文件控制在 650 行内。
2. **收敛 `window_mgr.h`（L257–263）的 5 张平行窗口红黑树**
   - 当前 `window_li_`、`pending_frame_li_`、`move_li_`、`bounds_li_` 4 张 `std::map<int64_t, ...>` 均以 `window_id` 为键，另加 `frame_li_`（`std::map<std::pair<uint64_t, uint64_t>, int64_t>`）。每次移动/改尺寸/绑定 frame 都要查多张红黑树并在关窗时逐表清理。
   - 将 `pending_frame`、`pending_move`、`pending_bounds` 直接内联为 `Window`（或 `WindowEntry`）的 `std::optional` 字段，全局仅保留 1 张 `absl::flat_hash_map<int64_t, std::unique_ptr<Window>>` + 1 张 `absl::flat_hash_map<FrameKey, int64_t>`，关窗自动释放全部关联状态，杜绝状态残留与重复查表。
3. **收敛 `browser_main_parts.h`（L168–169）的平行 ask/timer 表**
   - 将 `new_window_timer_li_` 与 `new_window_ask_li_` 两张平行 `std::map<uint64_t, ...>` 合并为单一 `absl::flat_hash_map<uint64_t, NewWindowAsk>`（`OneShotTimer` 内联到 `NewWindowAsk` 结构体中），超时或应答后单次 `erase` 原子清理。
4. **清理客户端内部防御式回退**
   - 对内部调用链中已由入口契约保证非空的 `Window*` / `Isolate*` / `Context*` 去掉层层静默 `if (!ptr) return;` 兜底，改用 `CHECK` 暴露真实不变量违背；删除不再使用的历史回退分支。

## 三、测试

- 运行客户端主脚本定时器（`setTimeout`/`setInterval`/`clearTimeout`/`clearInterval` 嵌套取消）、多窗口并发创建/移动/改尺寸/关闭、以及 `new_window` 超时/应答竞争测试。

## 四、相对参考路径

- `embed/client/host/runtime.h`
- `embed/client/host/runtime.cc`
- `embed/client/host/module_loader.h`
- `embed/client/window_mgr.h`
- `embed/client/window_mgr.cc`
- `embed/client/window.h`
- `embed/client/window.cc`
- `embed/client/browser_main_parts.h`
- `embed/client/browser_main_parts.cc`

## 五、验收标准与执行命令

- `runtime.h`、`window_mgr.h`、`browser_main_parts.h` 消除全部平行 `std::map`，统一为单表内联状态 + `absl::flat_hash_map`。
- `runtime.cc` 拆分后单文件不超过 650 行。
- 执行 `./test.sh` 与客户端集成测试全绿。
