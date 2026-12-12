# 2005 --dev 模式主脚本 isolate 亚 50ms 热重启（保留预热内核与 GPU）

目标包: `embed/client/host`, `embed/client`, `crate/dev/cdp`
目标文件: `embed/client/host/runtime.h`, `embed/client/host/runtime.cc`, `embed/client/host/host_thread.cc`, `embed/client/window_mgr.cc`, `embed/client/browser_main_parts.cc`, `crate/dev/cdp/src/main.rs`
前置依赖: 1808, 1903

## 一、闭环目标

发挥 `web0` 单进程多线程架构相比 Electron 多进程树的独特开发体验优势：在 `--dev` 模式下，修改 `main.js`、权限规则或窗口形态时不再重启整个 Chromium 进程（省去渲染器预热、GPU/Metal 初始化与进程拉起开销），而是**保留已预热的 Blink/V8 与 GPU 线程，仅原子重置 `Web0Host` isolate、策略表与业务窗口**，实现亚 50ms 级主脚本热重启。

## 二、核心设计与规范要求

1. **主脚本 isolate 与状态机可重置生命周期**
   - 在 `embed/client/host/runtime.cc` 与 `host_thread.cc` 中提供 `ReloadHostScript()` 原语（仅在 `--dev` 启用，生产构建零开销）：
     1. 向旧 `Web0Host` 取消全部定时器与挂起异步调用，关闭旧窗口（或按选项复用主窗口仅刷新内容），清空 `host_service` 订阅表与 `grant_table`。
     2. 销毁旧 `v8::Isolate`（保留渲染线程 Blink 已初始化的进程级 V8 平台与 GPU 线程），解冻策略表为可写态。
     3. 基于 2001 的 V8 Snapshot 重建新 `Web0Host` isolate，重新加载并执行更新后的 `main.js`。
2. **文件监听与 `web0 dev` 联动**
   - `web0 dev`（`crate/dev/cdp`）监听 `main.js` 与 `ui/` 目录变更：
     - 仅 `ui/` 前端文件变更时通过 CDP 触发页面快速重载；
     - `main.js` 变更时发送热重启指令触发 `ReloadHostScript()`，并在控制台输出毫秒级重启耗时与新脚本异常堆栈。
3. **无残留内存泄漏校验**
   - 热重启期间必须彻底清理旧 isolate 的 `v8::Global`、未决 Promise、事件订阅与插件 `Context` 回调，连续热重启 20 次内存增长受控。

## 三、测试

- 集成测试在 `--dev` 模式下连续修改 `main.js`（改变窗口标题、权限白名单与初始形态）并触发 10 次热重启，验证新配置即时生效、无旧定时器/旧事件泄漏、单次热重启耗时 <50ms（不含页面重渲染）。

## 四、相对参考路径

- `embed/client/host/runtime.cc`
- `embed/client/host/host_thread.cc`
- `embed/client/window_mgr.cc`
- `embed/client/browser_main_parts.cc`
- `crate/dev/cdp/src/main.rs`

## 五、验收标准与执行命令

- `--dev` 模式下 `main.js` 变更可在不重启 Chromium 进程的前提下完成热重载，单次主脚本重载 <50ms。
- 生产构建不编译文件监听与热重启路径。
- 执行 `./test.sh` 与开发模式热重启集成测试全绿。
