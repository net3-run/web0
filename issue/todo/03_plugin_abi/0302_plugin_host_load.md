# 0302 宿主：加载插件、ESM 懒安装与上下文

目标包: embed
目标文件: ./embed/plugin/plugin_host.h, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/client/renderer_client.h, ./embed/client/renderer_client.cc, ./embed/client/browser_main_parts.cc
前置依赖: 0202, 0301, 0206

## 一、闭环目标

客户端启动时在 UI 线程上按配置规则加载插件动态库，调入口完成登记并校验模块名去重；通过 `web0:` 协议向白名单来源的页面提供纯 JS ESM 按需导入（`import { fn } from 'web0:<插件>'`），本卡不向 `globalThis` 挂全局对象（只读的全局 `web0` 是 1603 在这层之上另加的）；只有页面实际导入某个插件时才在该上下文懒实例化对应的 `v8::Function`，上下文释放时通知插件并回收它的全部状态。

## 二、核心设计与规范要求

1. 插件发现与配置解析规则（字段名遵守无复数规范）：
   - `client.json` 中的 `plugin_li` 每项若为名字（不含路径分隔符与扩展名），按 `<可执行文件目录>/plugin/<名字>/libweb0_<名字>.<后缀>` 查找（Windows 无 `lib` 前缀：`web0_<名字>.dll`；iOS 为随包签名 framework）；若为路径，则相对 `client.json` 所在目录解析。
   - 加载后调 `web0_plugin_main` 取得插件自声明的 `plugin_name`。以库自身声明的 `plugin_name` 为最终模块名；若出现重名插件，拒绝后加载者并打日志，加载失败只跳过不崩溃；进程生命周期内不卸载已加载的库。
2. 加载时机是启动，不是渲染线程起来之后：在 UI 线程上做（`BrowserMainParts::PreMainMessageLoopRun`），每条规范化路径在一个进程里只加载一次，登记表是进程级的。这样它不依赖渲染器什么时候就绪，1601 的主脚本线程与渲染线程读的是同一张表，1604 的启动顺序把它排在第 3 步。单进程下渲染器跑在独立的 `Chrome_InProcRendererThread` 上，不是 UI 线程；worker 另有自己的线程和 isolate。库用 `base::LoadNativeLibrary` 加载。`ContentRendererClient::RenderThreadStarted()` 只做渲染这一侧的准备，不加载库。
3. 纯 JS ESM 按需导入与零全局污染：
   - 客户端通过 `ContentClient::AddAdditionalSchemes` 注册 `plugin_scheme`（默认 `web0`）为 `standard_schemes`、`secure_schemes`、`cors_enabled_schemes`（`./engine/src/content/public/common/content_client.h:138`、`168`）。
   - 在 `ContentBrowserClient::RegisterNonNetworkSubresourceURLLoaderFactories`（以及 worker / service worker 对应 factory）拦截 `web0:<插件>` 请求：问 0206 的策略引擎，发起方来源被授予 `plugin:<插件名>` 或 `plugin:*` 才放行，跨源子 frame 按它自己的来源判。判定不在本卡写，本卡只把来源与模块名交给引擎。放行后返回由插件登记表动态生成的极薄 ESM 模块源码（只从内部原生加载器按需绑定该插件的导出函数与常量，例如 `const _m = __web0Bind('math'); export const { add, hash } = _m;` 或等价内建绑定机制，本卡不往 `globalThis` 写 `web0`）。
   - 未被页面 `import` 的插件在当前上下文零 V8 对象分配、零函数实例化开销。
4. frame 的挂载点是 `RenderFrameObserver::DidCreateScriptContext(context, world_id)`，在 `LocalWindowProxy::Initialize` 内同步触发；worker 的挂载点是 `ContentRendererClient::DidInitializeWorkerContextOnWorkerThread(context)`。默认只向 `world_id == 0` 的主 world 绑定内部原语，跨源子 frame 不安装。释放用 `WillReleaseScriptContext`，换 document 时保证幂等。主脚本的 isolate（1601）是第三类挂载点：没有 Blink，上下文由宿主在主脚本线程上直接建立并通知，挂在下面同一种槽上。
5. worker 的来源判定先核实：钩子触发时 worker 全局上的 `location` 是否已经可用；不可用则由创建它的 frame 把白名单许可带过去。
6. `PluginContext` 每个 isolate 的每个上下文一个，挂在 `v8::Context::SetAlignedPointerInEmbedderDataV2(slot, ptr, tag)` 上（`./engine/src/v8/include/v8-context.h:324`），槽位编号与 `EmbedderDataTypeTag` 避开 `gin::kEmbedderNativeGin`..`kEmbedderFuchsia` 及 Blink `ScriptState`（`./engine/src/gin/public/gin_embedders.h:18`）。回调里从当前上下文 O(1) 取回 `PluginContext`。它持有该上下文的全部 Rust 状态：强/弱句柄槽、不透明资源槽、闭包槽与挂起的 future；析构时按顺序清理（0304）。
7. 每个函数描述符对应一个 per-isolate 的 `v8::FunctionTemplate`，缓存在 `PluginIsolateData`（经 `isolate->SetData(slot, ptr)`，同样避开 Gin/Blink 槽位）中，避免 V8 反复建模板导致泄漏；上下文按需导入时只从模板取 `Function` 并返回给 ESM 模块。模板的 `data` 放描述符指针。
8. 安全模型写进文档：插件是进程内完全信任的原生代码，单进程没有沙箱隔离，插件崩溃即客户端崩溃。策略表是唯一的隔离手段：`plugin_li` 是上限，规则决定哪个来源能导入哪个模块。
9. 进入插件代码的每个回调都包 `v8::MicrotasksScope(kDoNotRunMicrotasks)` 与 `TryCatch`。插件的 panic 由 0303 入口转成 JS 异常，不穿过 V8。
10. isolate 归属线程以外的线程不碰 V8。插件后台线程回到 JS 线程走 0306 的任务投递；`v8::Isolate::RequestInterrupt` 只用来打断长时间脚本，不用来回传结果。
11. 不带界面的部分用 Rust，照总纲第三节第 9 条：登记表、模块名的去重与校验、导入请求的解析写成树内 crate。库的加载、V8 模板与 ESM 钩子留 C++。crate 的名字与文件在认领本卡时定，写进目标文件。

## 三、测试

- 宿主测试目标 `//web0:web0_plugin_host_test`：不依赖 Blink，直接建 isolate，加载测试插件，跑 ESM 与绑定片段断言按需实例化、重名拒绝与失败跳过。
- 页面 `<script type="module">` `import { add } from 'web0:example'` 成功；未导入的插件在本上下文零函数创建；`globalThis.web0` 为 `undefined`（本卡阶段如此，1603 之后它存在）。
- 跨源 iframe 导入 `web0:example` 被拒绝；白名单内 worker 导入成功。
- 连续导航 100 次，`PluginContext` 计数归零，无 V8 模板或句柄泄漏。

## 四、相对参考路径

- `./engine/src/content/public/common/content_client.h:138`
- `./engine/src/content/public/common/content_client.h:168`
- `./engine/src/content/public/browser/content_browser_client.h:1898`
- `./engine/src/content/public/renderer/content_renderer_client.h:103`
- `./engine/src/content/public/renderer/content_renderer_client.h:433`
- `./engine/src/content/public/renderer/render_frame_observer.h:116`
- `./engine/src/content/public/renderer/render_frame_observer.h:118`
- `./engine/src/content/public/renderer/render_frame_observer.h:120`
- `./engine/src/third_party/blink/renderer/bindings/core/v8/local_window_proxy.cc:297`
- `./engine/src/third_party/blink/renderer/core/workers/worker_thread.cc:709`
- `./engine/src/content/renderer/renderer_blink_platform_impl.cc:985`
- `./engine/src/third_party/blink/renderer/core/workers/worker_backing_thread.cc:133`
- `./engine/src/content/renderer/in_process_renderer_thread.cc:30`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:2116`
- `./engine/src/gin/public/gin_embedders.h:18`
- `./engine/src/gin/function_template.h:428`
- `./engine/src/third_party/blink/renderer/platform/bindings/v8_per_isolate_data.h:153`
- `./engine/src/base/native_library.h:73`
- `./engine/src/v8/include/v8-context.h:324`
- `./engine/src/v8/include/v8-isolate.h:1340`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0 web0:web0_plugin_host_test` 通过，上述测试全绿。
