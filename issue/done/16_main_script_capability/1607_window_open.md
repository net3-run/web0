# 1607 启动 JS 开窗：web0:window 的 open

目标包: embed
目标文件: ./embed/client/host/window_open.h, ./embed/client/host/runtime.cc, ./embed/client/host/host_thread.cc, ./embed/client/browser_main_parts.cc, ./embed/BUILD.gn
前置依赖: 1301, 1601, 0208

## 一、闭环目标

页面不再是命令行入口之后，启动脚本要能自己建第一个窗口。`import { open } from 'web0:window'` 的 `open({ url, ... })` 在主脚本线程发起，窗口在 UI 线程上由 1301 的 `WindowManager` 建出来，结果以 Promise 回到主脚本。这是 1603 内置模块与 1303 `web0:window` 之前的最小可用面。

## 二、核心设计与规范要求

1. 接口：`import { open } from 'web0:window'`，`open(opts) -> Promise<{ id }>`。`opts.url` 是必填字符串，相对路径从站点根 `app://localhost/` 算起，也可以是一个完整网址；`width`、`height` 是内容区尺寸；`frameless`、`transparent`、`on_top`、`fullscreen` 是布尔开关。没写的项取 `Config.window`，即 `--window-size`、`--frameless`、`--fullscreen` 与内置缺省值。
2. 线程：JS 在 `Web0Host` 线程；宿主把请求投到 UI 线程，`WindowManager::Create` 完成后把结果投回主脚本线程，再 resolve Promise。JS 线程不同步等 UI 线程。
3. 失败：URL 无效、窗口管理器已关闭、平台拒绝建窗时 Promise 以 `Error` 拒绝，错误串说明原因；参数类型不对时同步抛 `TypeError`。
4. 身份与策略：当前没有调用者身份，窗口一律是应用窗口；1602 接上 `win:create` 与来源白名单之后，这里改成按调用者放行。
5. 生命周期：Promise 还没回来时脚本结束，不影响窗口；窗口关掉后客户端按 1301 的规则退出，1604 再加保活。
6. 不做的：`move`、`shapeSet`、`close`、事件与多窗口能力是 1303 的 `web0:window`；本卡只有 `open` 与返回的 id。

## 三、测试

- 默认入口 `main.js` 写 `import { open } from 'web0:window'`，调 `await open({ url: 'index.html', width: 500, height: 400 })`，得到 `{ id }`，页面加载，关掉后退出码 0。
- 不写尺寸与开关：窗口取 `--window-size` 与内置值；写 `frameless: true` 时窗口无边框。
- `url` 不存在：窗口显示 1301 的错误页；`url: 1` 抛 `TypeError`。
- 入口不等 Promise 就结束：窗口仍然出现；脚本抛错时退出码 1，窗口照常。
- 全量：`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

## 四、相对参考路径

- `./embed/client/window_mgr.h`
- `./embed/client/host/runtime.cc`
- `./embed/client/browser_main_parts.cc`
- `./engine/src/base/task/bind_post_task.h:20`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 构建通过。
- 上述开窗用例全过；`./test.sh` 与 `./sh/clippy.sh` 通过。
