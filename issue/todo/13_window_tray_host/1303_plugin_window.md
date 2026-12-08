# 1303 窗口插件：web0:window 与模式预设

目标包: web0_plugin_window
目标文件: ./crate/builtin/window/Cargo.toml, ./crate/builtin/window/src/lib.rs
前置依赖: 0308, 0309, 1302

## 一、闭环目标

交付随客户端一起发布的内置扩展插件 `web0:window`（`window` 为保留插件模块名），完全基于公开的 `web0_plugin` SDK 编写，面向页面提供极简纯 JS ESM 按需导入接口，支持创建多窗口、切换模式预设、设置边界、程序化拖拽、监听窗口事件与查询当前平台能力。

## 二、核心设计与规范要求

1. 模块与导出设计（遵循 `./skill/js.md` 纯函数、无 `class`、数值枚举与扁平参数原则）：
   - 页面按需导入：`import { open, close, boundsSet, bounds, modeSet, dragStart, onMove, onClose, cap, MODE_PET } from 'web0:window'`。
   - 不透明窗口句柄：`Win` 实现 `Resource`，由 `open(opts) -> Promise<Own<Win>>` 创建。若页面不保存或丢弃 `Win` 引用由 GC 回收（或调用 `close(win)` 通过 `Take<Win>` 显式销毁，配置选项可控制是否在句柄释放时自动关闭窗口）。
   - 纯函数操作接口：
     - `open(opts)`：打开新窗口（`url`、`width`、`height`、`x`、`y`、`mode` 等）；
     - `close(win)`：显式关闭并释放句柄；
     - `boundsSet(win, rect)` / `bounds(win)`：异步读写 `[x, y, width, height]`（Rust 元组直转 JS 数组，适配解构）；
     - `modeSet(win, mode)` / `acceptEventsSet(win, allow)`：切换窗口模式与鼠标穿透；
     - `dragStart(win)`：程序化触发原生窗口拖拽；
     - `onMove(win, cb)` / `onClose(win, cb)`：把 JS 回调通过 0304 `v8::Private` 私有槽挂载到 `win` 句柄上（彻底杜绝窗口句柄与回调闭包相互引用的内存泄漏），返回取消句柄函数；
     - `cap()`：返回当前平台支持的能力矩阵（同步读取宿主位图，可直接走 Fast API 或一次性导出）。
2. 模式预设常量（数值常量而非魔法字符串）：
   - `MODE_NORMAL`（标准带边框窗口）
   - `MODE_FRAMELESS`（无装饰边框窗口）
   - `MODE_TRANSPARENT`（无边框 + 透明背景）
   - `MODE_PET`（无边框 + 透明背景 + 置顶 + 不进任务栏/Dock，适合电子宠物与悬浮挂件）
   - `MODE_TOOL`（置顶 + 不进任务栏/Dock 的工具浮窗）
   - `MODE_FULLSCREEN`（全屏模式）
3. 严格拒绝不降级：若某平台不支持请求的模式或开关（如 Wayland 不支持置顶、Android/iOS 不支持多桌面浮窗穿透），`open` / `modeSet` / `acceptEventsSet` 直接拒绝 Promise 并给出明确原因。
4. 通过 0309 `script/pluginBuild.js` 编译并在打包客户端时放入默认插件目录 `<可执行文件目录>/plugin/window/`，自动产出一份带完整 JSDoc 注释的 `web0.window.js` 存根。

## 三、测试

- 假宿主测试 `cargo test -p web0_plugin_window`：验证全部模式预设标志位映射、边界元组转换与 `Win` 资源释放。
- 端到端测试（macOS 客户端 `--test`）：ESM 导入 `web0:window`，创建子窗口、设置边界移动、监听 `onMove`、调用 `close` 后句柄二次操作报 `resource closed`。
- 无多窗口能力模拟下调用 `MODE_PET` 验证明确 reject 而非静默降级。

## 四、相对参考路径

- `./crate/sdk/plugin/src/lib.rs`
- `./script/pluginBuild.js`

## 五、验收标准与执行命令

- `bun script/pluginBuild.js` 构建 `plugin_window` 通过并生成 `web0.window.js`，客户端端到端测试全绿。
