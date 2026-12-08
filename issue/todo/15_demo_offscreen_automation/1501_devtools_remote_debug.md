# 1501 DevTools 远程调试与 `devtools` 特性

目标包: embed
目标文件: ./embed/client/switch.h, ./embed/client/switch.cc, ./embed/client/browser_main_parts.cc, ./embed/client/browser_main_parts.h, ./embed/BUILD.gn
前置依赖: 0203

## 一、闭环目标

`devtools` 打开的构建认 `--remote-debugging-port` 与 `--remote-debugging-pipe`：DevTools 前端、`web0_cdp`（1503）与任何 CDP 客户端都能连上每一个窗口。`devtools` 关闭的构建没有前端资源，也不认这两个开关，进程不开放任何调试入口。

## 二、核心设计与规范要求

1. 体积账先摆清（2026-12-08 实测）：前端资源包 `devtools_resources.pak` 是 4.45 MB，随 `web0_devtools` 进不进 `web0.pak`，`embed/BUILD.gn` 的 `repack("pak")` 已经这么写。按符号名能归属到后端的代码只有约 1.7 MB：Blink 的协议处理器 0.42、Blink 的 inspector 0.76、`v8_inspector` 0.43、content 侧 0.07。后端留在产物里，不为这 1.7 MB 去动 Blink core。
2. 远程调试服务由嵌入方起，`//content` 自己不开端口。带 `devtools` 的构建在主循环起来之后读开关：`--remote-debugging-port=<n>`，`0` 取空闲端口并把实际端口写到标准错误与 `<用户数据目录>/DevToolsActivePort`；`--remote-debugging-pipe` 走文件描述符 3 与 4，容器与 CI 里用。入口是 `content::DevToolsAgentHost::StartRemoteDebuggingServer` 与 `StartRemoteDebuggingPipeHandler`，前端的 `devtools://` 页面由同一个服务提供。
3. 只监听回环地址，不认 `--remote-allow-origins` 以外的放宽。默认关闭是安全边界，不只是体积：没有 `devtools` 的构建在编译期去掉这段代码（`web0_devtools` 的 buildflag），带开关也没有入口。
4. 开关集中在 `switch.h` 与 `switch.cc`：客户端自己的开关都在这里定义、解析与校验，其余参数原样交给 Chromium（0202 第 9 条）。`--offscreen` 一族（1502）后续加在同一个地方。
5. 协议域可裁（可选，归 0606 的后续）：Blink 侧每个域是一族 `blink::protocol::<域>`，`Audits`、`DOMSnapshot`、`IndexedDB`、`CacheStorage` 这些自动化用不到的域可以从域清单 `inspector_protocol_config.json` 摘掉，属于改静态模块清单。量到收益再立项，本卡不做。

## 三、测试

- `devtools` 开：启动后读 `http://127.0.0.1:<端口>/json/list` 能列出窗口，`web0-cdp eval`（1503）读到 `document.title`，浏览器打开 `devtools://devtools/bundled/devtools_app.html` 能连上。
- `devtools` 关：同样的启动参数下端口连不上，`lsof -p <pid>` 里没有监听套接字，`web0.pak` 比开着时小 4.45 MB 左右。
- 两种构建各启停一次，退出走 0202 的顺序，退出码 0。

## 四、相对参考路径

- ./engine/src/content/public/browser/devtools_agent_host.h
- ./engine/src/content/browser/devtools/devtools_http_handler.cc
- ./engine/src/content/shell/browser/shell_devtools_manager_delegate.cc
- ./embed/BUILD.gn

## 五、验收标准与执行命令

- `bun script/build.js --features preset-full,jit`（含 `devtools`）与 `--features preset-standard,jit`（不含）各出一个客户端，第三节两组成败都对得上。
