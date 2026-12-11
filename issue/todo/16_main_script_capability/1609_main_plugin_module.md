# 1609 主脚本导入插件模块

目标包: embed, web0_plugin
目标文件: ./embed/client/host/module_loader.cc, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_loader.cc
前置依赖: 0307, 1601, 1603

## 一、闭环目标

主脚本能像页面一样按需导入插件模块，例如 `loadPlugin(['tray'])` 之后 `import { create, menuSet, onClick } from 'web0:tray'`，托盘与菜单因此可以建在启动脚本里（1306 的托盘半边、1305 的演示收尾都等它）。

## 二、核心设计与规范要求

1. 现状与缺口：`PluginLoader`（渲染器侧）按 `PluginHost` 的表为页面与 worker 合成插件模块；`ModuleLoader`（主脚本侧，`embed/client/host/module_loader.cc`）只服务 `BuiltinModule`，`web0:tray` 这类名字直接抛「no module of the client named」。页面能导入插件，主脚本不能。
2. 复用插件绑定而不是另写一套：模块的导出表与函数绑定走现有的 `BuiltinSource`/`BuiltinCall` 那一层，主脚本的调用者记为 `kCallerMain`；插件上下文（`PluginContext`）在主脚本的 isolate 与宿主线程上注册，`HostService` 的上下文种类用 `kHost`，能力按 `msg:host` 先例由宿主全量授予。
3. 线程纪律：插件函数可能同步调用宿主（窗口服务等），主脚本的插件上下文必须挂在宿主线程的序列上，不得借用渲染线程的 runner；`env.run_on_ui` 的闭包与页面插件一样受 1302 的时长限制。
4. 生命周期：插件上下文随 runtime 的 Stop 注销，句柄与资源在宿主线程上释放；`loadPlugin` 尚未完成时的导入报可读的错误，不挂起。
5. 策略：插件仍在 `loadPlugin` 的白名单内才可导入；导入一个未加载的插件名是模块解析失败，与页面侧一致。

## 三、测试

- 宿主测试：主脚本上下文（`kHost`）绑定插件模块的 `__web0Bind` 表项，导出裁剪按 `kCallerMain`；未 `loadPlugin` 的名字解析失败；Stop 后插件上下文注销、资源释放一次。
- 端到端（macOS 客户端 `--test`）：`loadPlugin(['tray'])` 后主脚本 `import 'web0:tray'`，`create`/`menuSet`/`onClick` 各调一次；托盘图标出现并在 `rm` 或退出后消失；1306 的宠物演示把托盘菜单接上。

## 四、相对参考路径

- `./embed/client/host/module_loader.cc`
- `./embed/plugin/plugin_loader.cc`
- `./embed/plugin/plugin_context.cc`
- `./crate/builtin/tray/src/lib.rs`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 通过；上述测试全绿；1306 的演示在托盘菜单下跑通。
