# 2007 清除 web0-cdp 全部 5 处定时轮询，改为纯事件驱动与 MutationObserver

目标包: `crate/dev/cdp`
目标文件: `crate/dev/cdp/src/server.rs`, `crate/dev/cdp/src/launch.rs`, `crate/dev/cdp/src/main.rs`, `crate/dev/cdp/src/conn.rs`
前置依赖: 1504

## 一、闭环目标

`web0-cdp`（即 `web0 dev` 与 AI 视觉自动化驱动底座）目前存在 5 处固定间隔 `thread::sleep` 轮询：本地静态服务器 10ms `WouldBlock` 轮询 `accept()`、启动浏览器后 20ms 轮询 `DevToolsActivePort` 文件、20ms 轮询 HTTP `/json/list` 等待 page 出现、20ms 轮询 `document.readyState`、以及 100ms 轮询 `document.querySelector`。本卡将这 5 处轮询全部清零，改为阻塞内核事件唤醒、CDP 事件流与 `MutationObserver`，实现零空转 CPU、零轮询抖动与毫秒级响应。

## 二、核心设计与规范要求

1. **`server.rs:31,73-81`：消除 10ms `WouldBlock` 轮询 `accept()`**
   - 删除 `listener.set_nonblocking(true)` 与 `TICK = 10ms` 轮询分支；保持 `TcpListener` 为阻塞模式（空闲时 0% CPU 挂起在内核）。
   - `Server::drop()` 将 `stop` 置 `true` 后，向 `self.addr` 发起一次回环 `TcpStream::connect` 立即唤醒阻塞中的 `accept()` 并优雅退出线程（0ms 关闭延迟）。
   - 顺手将 `read_head` 中的 `vec![0; HEAD_MAX]`（每次 HTTP 请求 16KB 堆分配）改为栈上定长缓冲 `[0u8; HEAD_MAX]`。
2. **`launch.rs:26,286-334`：消除双 20ms 端口与页面轮询**
   - **消除 `DevToolsActivePort` 文件 20ms 轮询**：将子进程 `stderr` 设为 `Stdio::piped()`，阻塞逐行读取直到匹配 `DevTools listening on ws://...` 立即提取调试端点（或优先使用 CDP `--remote-debugging-pipe` 管道直连），子进程提前退出时管道 EOF 立即返回错误，零文件轮询。
   - **消除 `/json/list` 20ms HTTP 轮询**：拿到浏览器级 WebSocket 后直接发送 `Target.setDiscoverTargets({ discover: true })`，阻塞等待 `Target.targetCreated`（`type == "page"`）事件即可，零重复 HTTP 探测。
3. **`main.rs:46-49,313-333,388-411`：消除 20ms `await_load` 与 100ms `Wait` 轮询**
   - **`await_load`**：在导航前开启 `Page.enable`，先做一次同步检查（若已非 `about:blank` 且 `complete` 直接返回），否则阻塞等待 CDP `Page.loadEventFired` 事件（超时走 socket read timeout），彻底删除 `LOAD_POLL = 20ms` 轮询。
   - **`Step::Wait { selector }`**：通过 `Runtime.evaluate(..., awaitPromise: true)` 一次性在页面内执行 `MutationObserver` 等待脚本（元素已存在立即 resolve；否则监听 `document.documentElement` 的 `childList`/`subtree`/`attributes` 变化并在元素出现的同一微任务 resolve，配合单次超时定时器），将最多 150 次跨进程轮询压为 **1 次往返**，彻底删除 `POLL = 100ms` 轮询。

## 三、测试

- 运行 `crate/dev/cdp` 全部单元测试与集成测试（`cdp.rs`、`run.rs`），补充快速关闭 `Server` 无延迟、子进程异常崩溃立即可观测、动态插入 DOM 节点触发 `Step::Wait` 的毫秒级响应测试。
- 静态检查确认 `crate/dev/cdp/src/` 下除用户显式脚本指令 `Step::WaitMs` 外，零 `thread::sleep` 与轮询常量。

## 四、相对参考路径

- `crate/dev/cdp/src/server.rs`
- `crate/dev/cdp/src/launch.rs`
- `crate/dev/cdp/src/main.rs`
- `crate/dev/cdp/src/conn.rs`

## 五、验收标准与执行命令

- `crate/dev/cdp/src/` 删除 `TICK`、`POLL`、`LOAD_POLL` 全部轮询常量与 5 处轮询循环。
- 空闲静态服务器 0% CPU 唤醒；`Step::Wait` 单次往返完成等待。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
