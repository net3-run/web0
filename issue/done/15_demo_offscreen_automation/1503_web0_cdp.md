# 1503 `web0_cdp`：DevTools 协议客户端

目标包: web0_cdp
目标文件: ./crate/dev/cdp/Cargo.toml, ./crate/dev/cdp/src/lib.rs, ./crate/dev/cdp/src/conn.rs, ./crate/dev/cdp/src/socket.rs, ./crate/dev/cdp/src/cmd.rs, ./crate/dev/cdp/src/error.rs, ./crate/dev/cdp/src/main.rs, ./crate/dev/cdp/tests/cdp.rs, ./crate/dev/cdp/examples/eval.rs, ./crate/dev/cdp/README.mdt, ./crate/dev/cdp/i18n/zh/README.md
前置依赖: 无

## 一、闭环目标

一个不依赖插件 SDK、不依赖引擎的纯 Rust crate：连上任何一个 Chromium 的远程调试端点，发 CDP 命令、收事件。二进制 `web0-cdp` 先给两条最常用的命令：`eval` 求值、`screenshot` 截图。它对着系统里装的 Chrome 就能开发与测试，不必等客户端。

## 二、核心设计与规范要求

1. 遵循 `./skill/rust.md`：错误在 `error.rs` 用 `thiserror` 透明转发，JSON 用 `sonic-rs`，名字不带英文复数，多值加 `_li`。
2. 三种连接：`http://127.0.0.1:<端口>/json/version` 取浏览器级端点；`/json/list` 取每个页面的端点；`--remote-debugging-pipe` 的文件描述符 3 与 4，消息以 `\0` 分隔。
3. WebSocket 客户端自己写，只做 RFC 6455 的客户端半边：握手、掩码、分片、ping 与 pong、关闭帧，不带 TLS，因为调试端点只在本机。
4. 不引入异步运行时。规范里的 qio 在本机不存在（2026-12-08 核实），一个连接一条线程、阻塞读写就够：`send` 写出一条命令，等到对应 id 的回包才返回，路上收到的事件先进队列。连接走回环，延迟是微秒级，异步带来的复杂度换不到东西。代价是没有超时：一条命令要等到回包，页面里的求值不返回就一直等；只有 `event_wait` 带时限。
5. 协议类型不生成：命令名是字符串，参数用 `sonic_rs::Value` 组。常用的给薄封装（`cmd.rs`）：`Page.navigate`、`Page.captureScreenshot`、`Runtime.evaluate`、`Input.dispatchMouseEvent`、`Input.dispatchKeyEvent`、`Emulation.setDeviceMetricsOverride`、`Target.attachToTarget`。事件按方法名取：`event_li(method)` 把队列里已到的事件交给调用方。`Page` 域的事件要先发 `Page.enable` 才会送出来。
6. 接口：`Endpoint`（HTTP 地址或管道）、`Client::open`、`Client::send`、`Client::event_li`、`Client::close`；页面级操作先经 `Target` 贴到一个目标上，session id 由 crate 管。
7. 二进制入口只有命令行与打印：`web0-cdp --port <n> eval '<表达式>'` 把结果以 JSON 打到标准输出；`web0-cdp --port <n> screenshot out.png`；退出码：0 成功，2 用法错，3 连不上，4 页面里抛了异常。脚本化测试（`run`）在 1504。
8. 连接的细节以 161 的源码为准（行号见第四节）。浏览器级端点取自 `/json/version` 的 `webSocketDebuggerUrl`。调试用的 HTTP 服务回了 `Content-Length` 之后不关连接，不理 `Connection: close`，所以读完响应头之后按 `Content-Length`、chunked 或读到连接结束三种方式取体，各带体积上限。管道只支持默认的 ASCIIZ 模式；`--remote-debugging-pipe=cbor` 不支持。
9. `event_wait` 只在 unix 上有，靠 `poll(2)` 等描述符可读，带回环与超时。管道那一头包了一层 `BufReader`，一次可能读进多条消息，所以等之前先看缓冲里有没有整条消息（JSON 正文里没有裸 NUL，NUL 就是结尾），有就不 poll。不看的话，已经在缓冲里的下一条会被漏掉，白等到超时（审查发现，已修）。
10. 测试里启动管道模式的 Chrome：管道两端经 `pre_exec` 放到子进程的 3 与 4 上。`dup2` 在两个号相同时什么也不做，close-on-exec 的标志原样留着，Chrome 一 exec 描述符就没了，随即以状态码 13 退出（它一起来就查这两个描述符在不在，`devtools_pipe::AreFileDescriptorsOpen`）。`cargo test` 把所有测试放在一个进程里，3 号早被占了，碰不到；nextest 一条测试一个进程，3 号正好空着，就撞上了。测试里的 `dup_at` 在同号时只清标志。
11. 工作区的成员从逐个列出改成 `crate/*/*` 与 `app/*`，新 crate 不用再登记。

## 三、测试

- 用系统 Chrome 起一个端点：`--headless=new --remote-debugging-port=0 --user-data-dir=<临时目录>`，从 `DevToolsActivePort` 读端口。找不到 Chrome 的机器上这些测试跳过，并在输出里说明。`--user-data-dir=<目录>` 必须写成一个参数，拆成开关和路径两个会被当成两个目标，无头模式直接退出。
- `Runtime.evaluate` 的 `1+1` 回 2；异常时回包带 `exceptionDetails`，映射成错误。
- `Page.navigate` 到 `data:text/html,<title>x` 后再求值读 `document.title` 是 `x`。
- `Page.captureScreenshot` 的回包解 base64 后前 8 个字节是 PNG 的魔数。
- 管道模式一例（Chrome 支持 `--remote-debugging-pipe`）。
- `socket.rs` 的分帧：一条跨多个帧的消息、掩码、ping 回 pong、八字节长度的帧、RFC 6455 附录里的握手摘要。
- 2026-12-09 实测：系统里装的 Chrome 是 158。`cargo +nightly test -p web0_cdp` 集成测试 14 条加文档测试 1 条全过；`cargo +nightly nextest run -p web0_cdp` 14 条全过（管道那一条在 nextest 下失败过，原因见第二节第 10 条）。使用演示 `examples/eval.rs` 对着一个无头的 Chrome 跑通：输出 `2`、`"x"` 与截图的字节数，退出码 0。二进制实测：`eval 'location.href'` 回出 data 地址，`screenshot` 落盘的是 756 乘 469 的 PNG。

## 四、相对参考路径

- ./skill/rust.md
- ./engine/src/content/browser/devtools/devtools_http_handler.cc
- ./engine/src/content/public/browser/devtools_agent_host.h
- ./engine/src/content/browser/devtools/devtools_pipe_handler.cc
- ./engine/src/content/browser/devtools/devtools_agent_host_impl.cc:221
- ./engine/src/components/devtools/devtools_pipe/devtools_pipe.cc:60
- ./engine/src/chrome/app/chrome_main_delegate.cc:1321

## 五、验收标准与执行命令

- `cargo test -p web0_cdp` 全绿，`./sh/clippy.sh` 零警告。
- 2026-12-09：`./sh/clippy.sh` 退出码 0，`./test.sh` 全绿（JS 71 条，Rust 56 条）。
