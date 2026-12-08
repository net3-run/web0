# 1603 默认注入：内置模块与全局命名空间

目标包: embed, web0_plugin_app
目标文件: ./embed/plugin/builtin.h, ./embed/plugin/builtin.cc, ./embed/plugin/inject.h, ./embed/plugin/inject.cc, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/BUILD.gn, ./crate/builtin/app/Cargo.toml, ./crate/builtin/app/src/lib.rs
前置依赖: 0302, 0306, 1601, 1602

## 一、闭环目标

创建窗口、切形态、拖拽、保活这些函数默认就在 JS 里。`window` 与 `app` 是保留的内置模块，不用在 `plugin_li` 里写，随客户端一起发布。通过来源白名单的上下文在建立时就有只读的全局 `web0`，`web0.window`、`web0.app` 与 `plugin_li` 里的插件都在上面，页面一行配置都不用写。原有的 `import { ... } from 'web0:<模块>'` 照常可用，两种写法拿到的是同一批函数。

## 二、核心设计与规范要求

1. 内置模块：登记表里 `window`（1303）与 `app` 是保留名，`plugin_li` 里出现同名插件时，拒绝后加载的那个。内置模块随客户端发布：动态库形态放进 `<可执行文件目录>/plugin/` 下的固定位置，静态链接形态走 1401 的 `static_plugin_li`。它们在主脚本与页面里都可用，不用配置。
2. `web0:app`（`web0_plugin_app`，目录 `crate/builtin/app`）的导出：
   - 同步常量：`arg_li`（命令行里目标之后的参数）、`app_dir`、`exe_dir`、`config_path`、`name`、`version`、`window_opt`（清单 `window` 块的原样只读副本）；
   - `keepAlive(on)` 与 `exit(code)`；
   - `on(kind, cb)` 与 `off(kind, cb)`，`kind` 是 `window_all_closed`、`before_quit`、`new_window`、`unresponsive`、`error` 之一。

   页面上下文里这个模块按能力裁剪：没有 `app:lifecycle` 时只有只读常量；有了也只多出 `keepAlive` 与 `exit`，事件只发给主脚本，不发给页面。
3. 三类上下文，三套注入，判定都在建立上下文的那一刻：
   - 主脚本（1601 的 isolate）：全部内置模块，加 `plugin_li` 里的全部插件；
   - 白名单来源的主 world（页面与 worker）：`web0` 上的命名空间按该窗口被授予的能力裁剪，页面拿不到的函数不出现在对象上；
   - 其它（白名单外的来源、跨源子 frame、隔离 world）：不安装，`web0:` 的加载请求照 0302 拒绝。

   worker 没有窗口句柄，只拿到模块级的函数，能力按创建它的窗口算。
4. 全局 `web0` 的做法：上下文建立时在 `globalThis` 上定义一个冻结的 `web0` 对象，每个模块名是一个访问器属性，第一次访问时才从登记表绑定该模块的命名空间，绑定的结果由宿主记住，之后再访问给的是同一个对象。访问器属性冻结之后照常可用，只是不能再改，所以冻结与惰性两样都保得住；不把访问器改写成数据属性，冻结之后那一步做不了。没碰过的模块依然是零函数实例化，0302 的懒安装不变。命名空间与 ESM 导入共用同一批 `v8::Function`，不存在两份实现。
5. 页面操作自己的窗口：`web0:window` 导出 `self()`，返回本上下文所属窗口的不透明句柄，同一上下文里是同一个对象。这个函数只在页面的上下文里导出，主脚本与 worker 的上下文里没有它。页面没有 `win:others` 时拿不到别的窗口的句柄，传进来的句柄一律 `NotAllowed`。
6. 主脚本 isolate 里的模块：`web0:<模块>` 由宿主直接做成合成 ES 模块（`v8::Module::CreateSyntheticModule` 与 `SetSyntheticModuleExport`，`./engine/src/v8/include/v8-script.h:371`、`:401`），静态导入与动态导入都在 1601 的解析回调里落到同一张表，不经过 URL 加载器。页面里的 `web0:` 仍走 0302 的薄 ESM 源码。
7. `PluginContext` 多一种归属：主脚本 isolate 的上下文挂在同一种 embedder 槽上，没有 Blink，`web0_plugin_host_test` 本来就是这么跑的。SDK 的异步与回调（0306、0308）按「上下文所属线程」工作，主脚本线程只是多了一个这样的线程。
8. 插件代码可能同时被渲染线程、worker 线程与主脚本线程调用。SDK 文档写明：插件函数必须线程安全，进程级状态自己加锁或用线程局部存储；`env` 与句柄不得跨线程传递，跨线程只走 0308 的 `JsChannel`。
9. 编辑器补全：0309 的 JSDoc 存根之外多给一份 `web0.global.js`，声明全局的 `web0`，内容引用各模块的存根，不重复写注释。
10. 安全边界沿用 1602。全局对象只是入口更方便，放行与否仍在宿主服务里按调用者身份与能力判定。命名空间是冻结的，页面改不了也删不掉，但页面可以用自己的变量遮蔽它。

## 三、测试

- `cargo test -p web0_plugin_app`（假宿主）：导出齐全；`on` 与 `off` 的登记与注销；没有 `app:lifecycle` 时 `keepAlive` 与 `exit` 为 `NotAllowed`。
- 宿主测试目标（不依赖 Blink）：主脚本 isolate 里 `import { add } from "web0:example"` 与 `web0.example.add` 是同一个函数；没访问过的 `plugin_li` 插件零函数实例化；访问前后 `web0.example` 都是访问器，对象始终冻结，两次访问拿到同一个命名空间对象。
- 页面端到端（macOS 客户端 `--test` 给一个 `file://` 页面，它在白名单的默认值里）：`typeof web0 === "object"`、`Object.isFrozen(web0)`，不写 import 就能调 `web0.example.add(1, 2)`；同一页里嵌一个白名单外来源的 iframe，里面 `web0` 为 `undefined`。
- `plugin_li` 里写了 `window`：加载时报拒绝，先加载的内置模块不受影响。
- 从主脚本 isolate 调一次宿主服务（1302 并入）：执行在 UI 线程，结果回到主脚本线程，断言两头的线程。

## 四、相对参考路径

- `./engine/src/v8/include/v8-script.h:303`
- `./engine/src/v8/include/v8-script.h:371`
- `./engine/src/v8/include/v8-script.h:401`
- `./engine/src/content/public/renderer/render_frame_observer.h:116`
- `./engine/src/content/public/renderer/content_renderer_client.h:433`
- `./engine/src/gin/public/gin_embedders.h:18`

## 五、验收标准与执行命令

- `cargo test -p web0_plugin_app` 与 `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0 web0:web0_plugin_host_test` 通过，上述端到端用例全过。
