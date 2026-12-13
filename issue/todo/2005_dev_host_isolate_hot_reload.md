# 2005 --dev 模式主脚本 isolate 亚 50ms 热重启（保留预热内核与 GPU）

目标包: `embed/client/host`, `embed/client`, `crate/tool/cli`
目标文件: `embed/client/host/runtime.h`, `embed/client/host/runtime.cc`, `embed/client/host/host_thread.cc`, `embed/client/window_mgr.cc`, `embed/client/browser_main_parts.cc`, `crate/tool/cli/src/cmd/dev.rs`
前置依赖: 1808, 2001

## 一、闭环目标

发挥单进程多线程架构相比 Electron 多进程树的开发体验优势：`--dev` 下改 `main.js`、权限规则或窗口形态时不重启整个 Chromium 进程（省去渲染器预热、GPU/Metal 初始化与进程拉起），只原子重置 `Web0Host` isolate、策略表与业务窗口，实现亚 50ms 主脚本热重启。监听与客户端拉起放在 1407 的 `web0 dev`（`crate/tool/cli/src/cmd/dev.rs`）；`crate/dev/cdp` 只有 `eval`/`screenshot`/`run`，不是开发服务器。

## 二、核心设计与规范要求

1. **可重置的主脚本运行时（仅 `--dev` 编译）**
   - `Runtime` 增加 `ReloadHostScript()`：先向旧 isolate 取消 `timeout_timer_li_`/`interval_timer_li_`/异步调用、关闭业务窗口、清空 `plugin_li_`/`plugin_allow_li_`/`plugin_wait_li_`、`AppEvents::ClearSink()` 与 `grant_table`；再 `holder_.reset()` 销毁旧 `gin::IsolateHolder`（渲染线程的 `gin::V8Initializer` 与 GPU 线程保留）；最后按 2001 的快照重建 isolate、`PluginContext` 与 `ModuleLoader`，重新执行 `main.js`。
   - 复用 `Runtime::Start`/`Runtime::Stop` 的现有清理顺序，不复制第二套销毁逻辑；`g_runtime`、`alive_`、`isolate_atomic_` 在一次重置里成对切换。
   - `--dev` 是构建期开关（GN arg 或 `WEB0_DEV`），生产构建不编译监听与热重启路径，不用运行时布尔兜底。
2. **`web0 dev` 的文件监听**
   - `crate/tool/cli/src/cmd/dev.rs` 监听 `main.js` 与 `ui/`：仅 `ui/` 变更走 CDP 页面快速重载；`main.js` 变更向客户端发送热重启指令（本地 socket 或现有 UI 通道），并打印毫秒级耗时与异常堆栈。
   - 不新增第二套文件监听实现；插件 `src/` 与 `Cargo.toml` 的增量重编仍走 `script/lib/pluginWatch.js` 现有的 watcher，`web0 dev` 只做客户端编排。
3. **无残留**
   - 重置前后 `v8::Global`、未决 Promise、`AppEventSink`、插件 `Context` 回调必须成对释放；连续热重启 20 次内存增长受控。

## 三、测试

- `--dev` 集成测试连续修改 `main.js`（窗口标题、权限白名单、初始形态）触发 10 次热重启，验证新配置即时生效、旧定时器/旧事件不残留、单次 <50ms（不含页面重渲染）。
- 生产构建用 `gn args`/编译产物检查确认无 `ReloadHostScript` 与 watcher 符号。

## 四、相对参考路径

- `embed/client/host/runtime.cc`
- `embed/client/host/host_thread.cc`
- `embed/client/window_mgr.cc`
- `embed/client/browser_main_parts.cc`
- `issue/todo/1407_web0_cli.md`
- `script/lib/pluginWatch.js`

## 五、验收标准与执行命令

- `--dev` 下 `main.js` 变更不重启 Chromium 进程即可完成热重载，单次 <50ms；`ReloadHostScript` 只调一次 `Runtime::Stop` 的清理序列。
- 生产构建无热重启与监听代码。
- 执行 `./test.sh`、`cargo test -p web0_cli` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 B（功能目标成立，但“`web0 dev` 在 `crate/dev/cdp`”不成立，且依赖 2001 与 1808）。

- 前提核对：`embed/client/config.cc`、`main.cc`、`runtime.cc` 无 `--dev`、`ReloadHostScript`、watcher；`Runtime::~Runtime` 只 `holder_.reset()`。`crate/dev/cdp/src/main.rs` 的用法只有 `eval`、`screenshot`、`run`，没有 `dev`；`1407` 明确把 `web0 dev` 放在 `crate/tool/cli/src/cmd/dev.rs`，并复用 `web0_cdp` 的 launch/spec/compare。
- 已修：目标包从 `crate/dev/cdp` 改为 `crate/tool/cli`，目标文件改到 `crate/tool/cli/src/cmd/dev.rs`；补 `前置依赖 2001`（复用快照）；明确 `--dev` 是编译期开关，删掉运行时兜底。
- 排序：2001（快照）→ 1808（`runtime.cc` 拆分与容器收敛）→ 本卡。若 1808 先改完 `Runtime` 的成员表，本卡的清理序列按新成员重写。
- 与 P18/P19 重叠：1808 拆 `runtime.cc` 已改本卡的热重启路径；原 P19 的 `host_service` 状态机迁 Rust 已撤销，本卡不重复容器改造。
- 结论：保留但改写，B 类。
- **本机阻塞点（2026-12-13）**：依赖 2001 的快照结论（isolate 重建方式）与 1808 的 `Runtime` 成员收口；两者已归档，但 `--dev` 编译期开关、`web0 dev` 与 CDP 重载编排仍未落地，缺可跑的验收夹具，亚 50ms 无法在本机复现。
