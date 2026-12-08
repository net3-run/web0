# 1302 宿主服务 ABI：窗口原语与 UI 线程投递

目标包: embed, web0-plugin-sys, web0-plugin
目标文件: ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./crate/web0_plugin/src/host.rs
前置依赖: 0301, 0306, 1301

## 一、闭环目标

把 1301 窗口管理器与通用「把闭包投递到 Browser UI 线程执行」的能力通过 C ABI 函数表暴露给 Rust 插件，全部采用非阻塞异步往返与 `web0-plugin` 的类型安全封装，让窗口插件、托盘演示插件等系统扩展都走同一套 SDK 与异步调度机制。

## 二、核心设计与规范要求

1. 遵循 0301 的版本化表追加规则：在 `web0_pl_host_t` 末尾追加宿主服务组（含窗口创建、关闭、显隐、边界读写、模式设置、拖拽触发、平台能力查询、窗口事件订阅/取消，以及通用 UI 线程执行原语 `ui_post`）。
2. 全部异步往返，严禁渲染线程同步阻塞等 UI 线程（避免死锁与卡死所有窗口脚本）：
   - JS 线程（渲染线程或 Worker 线程）调用发起请求时，宿主绑定目标 `PluginContext` 弱标识并分配一次异步完成槽；
   - 经 `content::GetUIThreadTaskRunner({})`（`./engine/src/content/public/browser/browser_thread.h:68`）把执行任务投递到 Browser UI 线程；
   - UI 线程执行窗口管理器调用或插件提供的 `extern "C"` 回调后，把结果写入完成槽，并调用 0306 的跨线程 `wake` 投回原 `PluginContext` 所属线程；
   - 若发起请求的 `PluginContext` 已在等待期间销毁，UI 线程回调或回传时识别上下文已关闭并安全丢弃结果与释放槽，绝不野指针或触碰已销毁 V8 isolate。
3. 通用 UI 线程投递 `env.run_on_ui(f) -> impl Future<Output = Result<R, HostErr>>`：
   - 供需要调用平台原生 UI API 的插件使用（例如 macOS 的 `NSStatusItem` 必须在主 UI 线程操作）；
   - 将 Rust 闭包打包为类型擦除的 C 函数指针与上下文指针（遵循 `./skill/rust.md` 不用 `dyn`），UI 线程跑完后唤醒 future，Rust 侧恢复返回值。
4. 窗口事件流推送：UI 线程的窗口移动/关闭/焦点变化事件通过带 `context_id` 的轻量回调投回原 JS 线程（复用 0308 `JsChannel` 投递机制），目标上下文已关闭时自动反注册。
5. 拒绝与错误转发：宿主服务把窗口管理器的平台不支持错误或无效 `window_id` 错误码透传给 `web0-plugin` 的 `HostError`（`thiserror` 封装），最终自然转为 JS `Error`。

## 三、测试

- `cargo test -p web0-plugin-sys -p web0-plugin`：假宿主验证 `env.run_on_ui` 与窗口服务状态码转换、上下文关闭后丢弃分支。
- 宿主真实多线程集成测试：从渲染线程发起 `run_on_ui` 与窗口创建，分别在两头断言 `BrowserThread::CurrentlyOn(BrowserThread::UI)` 与返回渲染线程的线程 ID。
- 并发压测：连发 1000 次异步窗口边界查询同时触发页面导航销毁上下文，无崩溃、无悬挂 future、无内存泄漏。

## 四、相对参考路径

- `./engine/src/content/public/browser/browser_thread.h:68`
- `./engine/src/base/task/bind_post_task.h:20`

## 五、验收标准与执行命令

- `cargo test -p web0-plugin-sys -p web0-plugin` 与 `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0_plugin_host_test` 全绿。
