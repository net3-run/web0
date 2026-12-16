# 1606 启动 JS 的应用配置：应用名、插件与参数

目标包: embed
目标文件: ./embed/client/host/runtime.cc, ./embed/client/host/module_loader.cc, ./embed/client/host/host_thread.cc, ./embed/client/host/host_services.h, ./embed/client/browser_main_parts.cc, ./embed/client/config.h, ./embed/client/window_mgr.cc
前置依赖: 1601, 0302, 1301, 1607

## 一、闭环目标

入口 JS 是应用唯一的配置。它 `import { name, loadPlugin, arg_li } from 'web0:app'`，设置应用名、声明要加载的原生插件，并读命令行的其余参数；站点根由入口文件的位置决定，不另配。`client.json` 删除之后（0208），这些是它原来那几项配置唯一的去处。

## 二、核心设计与规范要求

1. 主脚本 isolate 里的 `web0:app` 是一个合成 ES 模块，和 1607 的 `web0:window` 同一条路：`ModuleLoader` 不读文件，`v8::Module::CreateSyntheticModule` 建立，导出 `name`、`loadPlugin`、`arg_li`。页面侧的 `web0:app` 由 1603 提供，不在本卡。
2. `name(text)`：应用名，用于窗口标题的缺省值与菜单栏的标题。只改一个进程级字符串（`SetClientName`，带锁），第一次建窗之后调用抛 `StateError`；改完把请求投到 UI 线程重建菜单栏。缺省仍是 `web0`。User-Agent 的 `<name>/<版本>` 在渲染器预热时就定了，那时启动脚本还没跑，所以这里改不到它；要给 UA 另一个名字只能走 `--user-agent`。
3. `loadPlugin(name_li)`：声明进程要加载的原生插件，替代 `plugin_li`。名字按 `<可执行文件目录>/plugin/<名字>/libweb0_<名字>.<后缀>` 找，写路径时相对入口目录（`Config::entry_dir`）。返回 Promise：宿主把请求投到 UI 线程，`PluginHost::Load` 完成后再唤醒主脚本线程；只允许在第一次建窗之前调用。它是上限，哪个来源能导入哪一个仍由 `allow` 的 `plugin:<名字>` 决定。
4. `arg_li`：一个冻结的数组，是入口之后的其余命令行参数。入口之后不再有 `--config`。
5. 站点根：入口 JS 所在目录，由 0208 在启动时确定，JS 没有改它的接口。`import.meta.url` 是 `app://localhost/<文件名>`。
6. 应用名与插件清单都只由主脚本设置：页面的 `web0:app` 不导出这两个接口。插件加载完成之前页面不存在，所以插件表仍然在读之前就绪，0302 的“启动后只读”不变。
7. 失败：应用名不是字符串、插件名不是字符串、建窗之后再调用，抛 `StateError`/`TypeError`；插件加载失败按 0302 的规则跳过并打日志，不拒绝整个调用。
8. 与 1602 的顺序：`loadPlugin` 只决定进程加载什么，不决定谁能导入；`allow(origin, ['plugin:name'])` 才放行导入。两者可以任意先后，第一次建窗之前都可以调。
9. 第一次建窗由 `WindowManager` 打上标记（`MarkWindowCreated`），之后 `name` 与 `loadPlugin` 拒绝。标记在建窗之前置位，避免 UI 线程与主脚本线程的竞态。

## 三、测试

- `--test main.js a b`：`arg_li` 是 `["a","b"]`，且数组被冻结。
- `name('Pet Demo')` 之后建窗：窗口标题的缺省值与菜单栏带 `Pet Demo`；建窗之后再调用抛 `StateError`。User-Agent 仍是启动时的 `web0`。
- `await loadPlugin(['example'])` 之后建窗，页面 `import { add, greet } from 'web0:example'` 得 5 与 `hello, web0`；日志有 `the plugin example is loaded`。
- 插件名不存在：`loadPlugin` 正常返回，日志警告，页面导入得 404，客户端不退出。
- `loadPlugin([1])` 抛 `TypeError`；`arg_li` 里写 `--config` 只是普通参数。
- 页面里 `import { name } from 'web0:app'` 报没有这个导出（1603 之前）。
- 全量：`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

## 四、相对参考路径

- `./embed/client/config.h`
- `./embed/client/host/runtime.cc`
- `./embed/client/host/host_services.h`
- `./embed/plugin/plugin_host.cc`
- `./embed/client/browser_main_parts.cc`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 构建通过。
- 上述参数、应用名与插件用例全过；`./test.sh` 与 `./sh/clippy.sh` 通过。
