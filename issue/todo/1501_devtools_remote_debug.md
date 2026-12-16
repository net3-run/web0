# 1501 DevTools 远程调试与 `devtools` 特性

目标包: embed
目标文件: ./embed/client/config.h, ./embed/client/config.cc, ./embed/client/devtools.h, ./embed/client/devtools.cc, ./embed/client/browser_main_parts.cc, ./embed/client/browser_main_parts.h, ./embed/client/main.cc, ./embed/BUILD.gn
前置依赖: 0203

## 一、闭环目标

带 `devtools` 的构建认 `--remote-debugging-port` 与 `--remote-debugging-pipe`：DevTools 前端、`web0-cdp` 与任何 CDP 客户端都能连上每一个窗口。不带 `devtools` 的构建没有前端资源，也不认这两个开关，进程不开放任何调试入口。

## 二、核心设计与规范要求

1. 体积账不变：前端资源包 `devtools_resources.pak` 约 4.45 MB，随 `web0_devtools` 进不进 `web0.pak`，`embed/BUILD.gn` 的 `repack("pak")` 已经有这个条件；另带 `inspector_overlay_resources.pak`。后端按符号归属约 1.7 MB，留在产物里，不为它改 Blink core。
2. 远程调试由嵌入方起，`//content` 不自己开端口。在主循环起来之后：
   - `--remote-debugging-port=<n>`：`n=0` 取空闲端口，把实际端口写到标准错误与 `<user data dir>/DevToolsActivePort`；`n>0` 绑该端口。只绑 `127.0.0.1`。
   - `--remote-debugging-pipe`：走文件描述符 3（读）与 4（写），容器与 CI 用；与 `--remote-debugging-port` 互斥。
   - 调用 `content::DevToolsAgentHost::StartRemoteDebuggingServer(std::move(factory), active_port_dir, frontend_dir)` 与 `StartRemoteDebuggingPipeHandler(base::DoNothing())`；关停时调对应的 `Stop*`。`DevToolsSocketFactory` 在 `devtools.cc` 里实现，照 `content/shell/browser/shell_devtools_manager_delegate.cc` 的 TCP 工厂写，只做回环。
3. 开关集中在 `config.h`/`config.cc`（0209 的开关解析），没有 `switch.h`/`switch.cc`。客户端只认自己的开关，其余原样交给 `//content`；`--remote-allow-origins` 是 Chromium 的开关，客户端不额外放宽。
4. 安全边界：默认关闭不只是体积，编译期也去掉这段代码（`WEB0_DEVTOOLS` buildflag）。关闭的构建收到这两个开关时报「this build has no devtools」并退出，不悄悄当普通窗口打开。
5. `--offscreen` 一族（1502）在同一个 `config.h`/`config.cc` 里加，不另起解析器。
6. 协议域裁剪（`Audits`、`DOMSnapshot`、`IndexedDB` 等从 `inspector_protocol_config.json` 摘掉）归 0606 的后续，本卡不做；量到收益再立项。

## 三、测试

- `devtools` 开：`web0 main.js --remote-debugging-port=0` 启动后，`curl http://127.0.0.1:<端口>/json/list` 能列出窗口；`web0-cdp -p <端口> eval 'document.title'` 返回页面标题；普通浏览器打开 `http://127.0.0.1:<端口>/devtools/inspector.html?ws=127.0.0.1:<端口>/devtools/page/<id>` 能连上（`devtools://` 是 Chromium 内部 scheme，外部浏览器打不开，不作验收）。
- `devtools` 关：同样的开关启动，进程打印「no devtools」并以非零码退出；`lsof -p <pid>` 没有监听套接字；`web0.pak` 比开着时小约 4.45 MB。
- `--remote-debugging-pipe`：照 1503 的管道测试把子进程换成 `web0 main.js --remote-debugging-pipe`（二进制本身没有 pipe 子命令，用 `web0_cdp` 的 `Endpoint::Pipe` 写一个小测试或 example），经 fd 3/4 发一条 `Runtime.evaluate`，拿到结果；关掉读端后进程按退出顺序结束。
- 两种构建各启停一次，退出走 1604 的顺序，退出码 0；`web0` 的日志里没有 `StartRemoteDebuggingServer` 的失败行。

## 四、相对参考路径

- ./engine/src/content/public/browser/devtools_agent_host.h
- ./engine/src/content/public/browser/devtools_socket_factory.h
- ./engine/src/content/browser/devtools/devtools_http_handler.cc
- ./engine/src/content/shell/browser/shell_devtools_manager_delegate.cc
- ./embed/BUILD.gn

## 五、验收标准与执行命令

- `bun script/build.js --features preset-full,jit`（含 `devtools`）与 `--features preset-standard,jit`（不含）各出一个客户端；两个都是全量构建，按小时计。
- 两个构建分别跑第三节的命令：开的那份端口可用、前端可连；关的那份报错退出、无监听。
- 本卡是 C 类：改的是嵌入方与客户端开关，必须重编才能验收。

### 甄别记录（2026-12-12）

- 分类 **C**：要改 `embed/client` 的开关解析与启动流程，并实际重编带/不带 `devtools` 的客户端才能验收；不能只靠单测。
- 前提核对：`embed/client/switch.h`/`switch.cc` 不存在，0209 已把客户端开关收进 `config.h`/`config.cc`（现在只有 `kSwitchTest`），目标文件已改；`embed/BUILD.gn` 的 `repack("pak")` 已按 `web0_devtools` 条件带 DevTools 前端，`embed/web0.gni`/`web0_flag.gni` 也已有 `web0_devtools`/`WEB0_DEVTOOLS`，这部分不用重做；`embed` 里目前没有任何 `DevTools` 启动代码，`StartRemoteDebuggingServer`/`StartRemoteDebuggingPipeHandler` 都在上游头里；`StartRemoteDebuggingServer` 要一个 `DevToolsSocketFactory`，卡里原先没提，补 `devtools.h/.cc`；`devtools://` 的验收写法不成立，改成 HTTP 前端地址。
- 依赖现状：0203 已归档；0606 未完成，但 `devtools` 特性现在只是「带前端资源」，不依赖 0606 的补丁就能工作，本卡可以先做；1503 的 `web0-cdp` 已归档，有 `eval`/`screenshot` 与 pipe 端点可测。
- 修订：`switch.h/cc` 改成 `config.h/cc`；补 `devtools.h/.cc` 的 socket 工厂；补 pipe 的 fd 3/4 与互斥；把 `devtools://` 验收改成 `http://127.0.0.1:<端口>/devtools/inspector.html`；删掉「按域裁剪」的可选段落到 0606，避免本卡范围膨胀。
- 顺序：先写 config 的开关解析与 `devtools.cc` 的工厂/启动，再改 `browser_main_parts` 的启动与关停；然后重编两个客户端验收；1502 的 `--offscreen` 开关加在同一处，建议 1501 先落，1502 复用。
- **甄别补记（2026-12-13 第二轮）**：8 处卡面事实全部命中，可直接开工：上游 API 在 `devtools_agent_host.h:145/:150/:157/:158`（HTTP server、pipe handler 各一对）；`//content` 不自开端口，生产调用只有 `shell_devtools_manager_delegate.cc:167-177` 的 `StartHttpHandler`，嵌入方仿 shell 或按卡走 `browser_main_parts`；`content/browser/BUILD.gn` 的 devtools_http_handler.cc（:818）与 devtools_pipe_handler.cc（:833）无条件编入，不调 `Start*` 就不开端口，`devtools` 特性只管前端资源；`DevToolsActivePort` 由 handler 按 `active_port_dir` 自写（`devtools_http_handler.cc:313`），嵌入方只传目录。验收需带/不带 `devtools` 两次全量重编，小时级；与 1502 共享 `config.cc` 开关与 `browser_main_parts` 改动面，两卡不得并行改同一段，1501 先行。
