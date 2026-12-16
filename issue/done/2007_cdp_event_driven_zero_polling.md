# 2007 清除 web0-cdp 全部定时轮询，改为事件驱动与 MutationObserver

目标包: `crate/dev/cdp`
目标文件: `crate/dev/cdp/src/server.rs`, `crate/dev/cdp/src/launch.rs`, `crate/dev/cdp/src/main.rs`, `crate/dev/cdp/src/conn.rs`
前置依赖: 1504

## 一、闭环目标

`web0-cdp` 目前仍有固定间隔 `thread::sleep` 轮询：`Server::run` 的 `TICK = 10ms` `WouldBlock` 轮询 `accept()`；`launch.rs` 的 `TICK = 20ms` 轮询 `DevToolsActivePort` 文件与 HTTP `/json/list`；`main.rs` 的 `LOAD_POLL = 20ms` 轮询 `document.readyState` 与 `POLL = 100ms` 轮询 `document.querySelector`。本卡把这五处清零，改为阻塞读、CDP 事件流与 `MutationObserver`。

## 二、核心设计与规范要求

1. **`server.rs`：阻塞 `accept()`**
   - 删除 `listener.set_nonblocking(true)` 与 `TICK`，`Server::run` 的 `accept()` 保持阻塞；`Server::drop` 将 `stop` 置位后向 `self.addr` 回环 `TcpStream::connect` 一次，唤醒 `accept()` 后退出。
   - `read_head` 的 `vec![0; HEAD_MAX]` 改栈上 `[0u8; HEAD_MAX]`。
2. **`launch.rs`：去端口文件与页面轮询**
   - 子进程 `stderr` 设 `Stdio::piped()`，阻塞逐行读到 `DevTools listening on ws://...` 即取端点；子进程提前退出时管道 EOF 立即返回错误，不再读 `DevToolsActivePort` 文件。
   - 拿到浏览器级 WebSocket 后发 `Target.setDiscoverTargets({ discover: true })`，阻塞等 `Target.targetCreated`（`type == "page"`），不再 20ms 轮询 `/json/list`。
3. **`main.rs`：`await_load` 与 `Step::Wait` 事件化**
   - `await_load` 导航前开 `Page.enable`，先同步查一次 `document.readyState === 'complete' && location.href !== 'about:blank'`，否则阻塞等 `Page.loadEventFired`（超时走 socket read timeout），删除 `LOAD_POLL`。
   - `Step::Wait { selector }` 用一次 `Runtime.evaluate(..., awaitPromise: true)` 在页面内跑 `MutationObserver`：元素已在则立即 resolve，否则监听 `document.documentElement` 的 `childList`/`subtree`/`attributes` 并在元素出现时 resolve，配合单次超时定时器；删除 `POLL`。
   - `Step::WaitMs` 是用户显式指令，保留 `thread::sleep`。

## 三、测试

- `crate/dev/cdp` 全部单测与集成测试（`tests/cdp.rs`、`run`）：快速关 `Server` 无延迟、子进程异常崩溃立即可观测、动态插入 DOM 节点触发 `Step::Wait` 毫秒级响应。
- `rg -n "thread::sleep|TICK|POLL|LOAD_POLL" crate/dev/cdp/src` 只剩 `Step::WaitMs` 一处。

## 四、相对参考路径

- `crate/dev/cdp/src/server.rs`
- `crate/dev/cdp/src/launch.rs`
- `crate/dev/cdp/src/main.rs`
- `crate/dev/cdp/src/conn.rs`
- `engine/src/content/public/browser/devtools_agent_host.h`

## 五、验收标准与执行命令

- `crate/dev/cdp/src/server.rs` 无 `set_nonblocking(true)`/`TICK`；`Server::drop` 用回环连接唤醒 `accept()`。
- `crate/dev/cdp/src/launch.rs` 无 `DevToolsActivePort` 文件轮询与 `/json/list` 轮询；`main.rs` 无 `LOAD_POLL`/`POLL`。
- 执行 `cargo test -p web0_cdp`、`./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`cargo test -p web0_cdp` 与 `./sh/clippy.sh` 可验，不需要构建客户端）。

- 前提核对：`server.rs` 仍有 `const TICK: Duration = Duration::from_millis(10)`、`listener.set_nonblocking(true)`、`WouldBlock => thread::sleep(TICK)`；`launch.rs` 仍有 `TICK = 20ms` 与 `DevToolsActivePort` 读取；`main.rs` 仍有 `POLL = 100ms`、`LOAD_POLL = 20ms`、`await_load` 的 `readyState` 循环与 `Step::Wait` 的 `querySelector` 循环。1504 的 `run` 已落地，行号比卡里写的整体后移。
- 已修：所有 `file:line` 引用改为 `Server::run`/`Server::drop`/`read_head`/`await_load`/`Step::Wait`/`Step::WaitMs` 符号；`/json/list` 与 `DevToolsActivePort` 的措辞保留但目标改为对应函数；验收命令化。
- 依赖：1504 已归档，无未归档依赖。
- 结论：保留，A 类。
