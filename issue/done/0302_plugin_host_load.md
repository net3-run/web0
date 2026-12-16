# 0302 宿主：加载插件、ESM 懒安装与上下文

目标包: embed
目标文件: ./embed/plugin/plugin_host.h, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_frame_observer.h, ./embed/plugin/plugin_frame_observer.cc, ./embed/plugin/plugin_loader.h, ./embed/plugin/plugin_loader.cc, ./embed/plugin/example/plugin.c, ./embed/client/renderer_client.h, ./embed/client/renderer_client.cc, ./embed/client/browser_client.cc, ./embed/client/content_client.cc, ./embed/client/browser_main_parts.cc, ./embed/BUILD.gn
前置依赖: 0202, 0301, 0206, 1601

## 一、闭环目标

客户端启动时在 UI 线程上按 `plugin_li` 加载插件动态库，调 `web0_plugin_main` 完成登记并校验模块名去重；通过 `web0:` 协议向白名单来源的页面提供纯 JS ESM 按需导入（`import { fn } from 'web0:example'`），只有页面实际导入某个插件时才在该上下文创建对应的 `v8::Function`，上下文释放时通知插件并回收全部状态。本卡不向 `globalThis` 挂 `web0`，只挂内部的 `__web0Bind`。

## 二、核心设计与规范要求

1. 发现与路径：`plugin_li` 的每项若不含分隔符与扩展名，按 `<可执行文件目录>/plugin/<名字>/libweb0_<名字>.<后缀>` 查找；macOS 的 `loadable_module` 产物是 `.so`，所以 `.dylib` 与 `.so` 都看；Windows 是 `web0_<名字>.dll`，Linux 是 `libweb0_<名字>.so`，iOS 是 framework。含分隔符或扩展名的一项按路径，相对 `client.json` 所在目录。`Config` 因此多存一个 `dir`。
2. 加载在 UI 线程的启动阶段完成（`BrowserMainParts::PreMainMessageLoopRun`，在预热和第一个窗口之前），每条路径用 `base::LoadNativeLibrary` 一次，进程生命周期内不卸载。`web0_plugin_main` 取回 `plugin_name` 与三个入口；名字必须是模块名（小写、数字、下划线，首字符是字母或下划线），空名、重名、ABI 不符、加载失败都只跳过并打日志，客户端照常启动。登记期间用静态 `loading_host_` 把 `add_fn`/`add_obj` 的调用接回当前 `PluginHost`，不往 ABI 表里塞宿主私有指针。
3. 登记表在 `PluginHost`：每个 `Plugin` 保存名字、函数（名字、参数标签、返回标签、入口）、资源描述符与两个上下文入口。`add_fn` 拒绝空名、重复函数名、缺入口、缺参数标签。表在启动后只读，渲染线程直接读，不拿锁。
4. `ContentClient::AddAdditionalSchemes` 注册固定的 `web0` 为 standard、secure 与 cors-enabled；`RendererClient::RenderThreadStarted` 给 Blink 注册 fetch。`client.json` 没有协议名这一项。
5. `PluginLoader`（`SelfDeletingURLLoaderFactory`）回答 `web0:<名字>` 与 `web0://<名字>/`：只接 GET/HEAD；模块名取 host，空则取 path 去掉首斜杠；没有 `request_initiator` 或 `IsModuleAllowed(origin, name)` 为假就 403；插件没加载就 404。放行后生成的源码是：
   ```js
   const _m = __web0Bind("example");
   export const add = _m.add;
   export const greet = _m.greet;
   export {};
   ```
   函数名不是 JS 标识符的跳过；响应是 `text/javascript; charset=utf-8`，带 `Access-Control-Allow-Origin: *` 与 `Cross-Origin-Resource-Policy: cross-origin`。浏览器在 navigation、worker 主脚本、service worker 更新与普通子资源四处都挂这个工厂；跨源页面拿到工厂也会被 loader 的 policy 拒掉。
6. `PluginFrameObserver` 从 `RendererClient::RenderFrameCreated` 建立，`DidCreateScriptContext` 只处理 `world_id == 0`，并且子 frame 必须与顶层同源（跨源 iframe 不建上下文，避免用顶层来源放行不该给它的插件），从 frame 的 `WebSecurityOrigin` 取来源，建 `PluginContext`。`PluginContext` 把 `this` 放在 context 的 3 号 embedder data 槽（tag 2，避开 debugger 的 0 与运行时的 1、2），装一个只读、不可枚举的 `__web0Bind`。来源没有任何可导入插件时不装。
7. `__web0Bind(name)`：查登记表、`IsModuleAllowed(origin_, name)`，再建一个对象，每个函数一个 `v8::Function`，`External` 指向登记表里的 `PluginFunction`；回调从当前 context 的 3 号槽取 `PluginContext`，上下文释放后再调用也不会解引用悬空指针。对象按模块名缓存，函数在第一次导入该模块时才创建。`WillReleaseScriptContext` 清模块与函数、调每个 `context_created` 过的插件的 `context_destroyed`、清 embedder 槽。`PluginContext` 的析构再兜一次。
8. 参数与返回值：已支持 `bool`、`i32`、`u32`、`i64`、`u64`、`f64`、`str`、`buf`、`ptr`；`str` 的 `Utf8Value` 与 `buf` 的 `BackingStore` 在整次调用期间由宿主持有，插件只在调用内使用。`value` 与 `future` 留给 0303/0306，遇到就报错。调用包 `v8::MicrotasksScope(kDoNotRunMicrotasks)` 与 `TryCatch`；`WEB0_PL_THROW`/`WEB0_PL_ERR_ARG` 各抛一个 JS `Error`/`TypeError`。
9. worker：`RendererClient::DidInitializeWorkerContextOnWorkerThread` 从 worker 的 `location.origin` 取来源，建 `PluginContext` 并装 `__web0Bind`；worker 没有 `WillReleaseScriptContext`，这一版把 context 挂到 worker 的 global 上（弱回调），global 回收时释放，等 0304 的 worker 生命周期卡收口。插件是进程内完全信任的原生代码，单进程没有沙箱。
10. 线程：登记表只在 UI 线程写，渲染线程与 worker 线程只读；插件函数在调用它的 JS 线程上同步执行，不在 UI 线程。

## 三、测试

- 页面（`app://localhost/index.html`，`--test <页面>`；当时的启动配置读 `client.json`，0208 之后由 1606 的 `import { loadPlugin } from 'web0:app'` 接回）：`import { add, greet } from 'web0:example'`，`add(2,3)` 得 5，`greet('web0')` 得 `hello, web0`；`typeof globalThis.web0` 是 `undefined`，`__web0Bind` 是函数。
- 插件按名字布局：`web0.app/Contents/MacOS/plugin/example/libweb0_example.so`，`plugin_li: ["example"]`，同样通过。
- 跨源：`--config <清单> --test http://127.0.0.1:18767/cross.html`，页面动态 `import('web0:example')` 失败，浏览器日志有一行 `the policy denies plugin example to http://127.0.0.1:18767`。
- 重名：`plugin_li` 写同一路径两次，第二次被拒，日志 `a plugin of that name is already loaded: example`，页面照常导入第一个。
- 加载失败：`plugin_li` 指不存在的文件，日志警告，页面启动，导入得到 `Failed to fetch dynamically imported module`。
- 导航：连续 10 次 `location.href = '?n=...'`，每次导入并调用成功，无崩溃。
- 未导入的插件：按代码路径，`PluginContext::Bind` 只在 `__web0Bind` 被调用时创建函数；没有导入就没有 `v8::Function`。
- worker：`DidInitializeWorkerContextOnWorkerThread` 已安装 `__web0Bind`，但当前构建里 `app://` worker 的 `postMessage` 没送到页面（0205 的遗留），端到端还没验出来；先记在这里，和 0306/worker 卡一起查。
- `web0_plugin_host_test`（gtest，直接链 `:plugin_host` 与 `:web0_plugin_example`）：加载 `web0_example.so`，断言 `Find("example")` 命中、同一路径第二次加载被去重、`add`/`greet` 两个函数在表里。实际运行为 `[1/1] PluginHost.LoadsAndDeduplicates`，`SUCCESS: all tests passed`；`bundled` 的数据经 mac 的 `bundle_data` 放到 `Contents/MacOS/plugin/example/libweb0_example.so`，测试从该目录直接找 `.so`。

## 四、相对参考路径

- `./engine/src/content/public/common/content_client.h:138`
- `./engine/src/content/public/common/content_client.h:168`
- `./engine/src/content/public/browser/content_browser_client.h:1898`
- `./engine/src/content/public/renderer/content_renderer_client.h:103`
- `./engine/src/content/public/renderer/content_renderer_client.h:433`
- `./engine/src/content/public/renderer/render_frame_observer.h:116`
- `./engine/src/content/public/renderer/render_frame_observer.h:118`
- `./engine/src/content/public/renderer/render_frame_observer.h:120`
- `./engine/src/base/native_library.h:73`
- `./engine/src/v8/include/v8-context.h:324`
- `./engine/src/gin/public/gin_embedders.h:18`

## 五、验收标准与执行命令

- `bun script/build.js` 通过。
- `engine/src/buildtools/mac/gn --root=engine/src check engine/out/<build_key> //web0:web0_client` 零错误。
- `engine/out/<build_key>/web0_plugin_host_test` 通过。
- `/tmp/web0_0302` 的页面、跨源、重名、加载失败、10 次导航用例全过；`./test.sh` 与 `./sh/clippy.sh` 通过。
