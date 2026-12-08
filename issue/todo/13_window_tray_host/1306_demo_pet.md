# 1306 端到端演示：电子宠物与多窗口

目标包: 根工作区
目标文件: ./example/pet/index.html, ./example/pet/pet.js, ./example/pet/client.json
前置依赖: 1303, 1304, 1305

## 一、闭环目标

提供完整的端到端电子宠物桌面演示工程：完全使用纯 JS（无 TypeScript、无 `class`）、ESM 按需导入 `web0:window` 与 `web0:tray`，综合验证无边框、透明渲染、置顶、不进任务栏/Dock、CSS 与程序化拖拽、动态鼠标穿透切换、系统托盘控制与多窗口派生，并核实全套工具链开发流。

## 二、核心设计与规范要求

1. 示例配置 `client.json`：
   - 配置 `plugin_li: ["window", "tray"]`、`plugin_scheme: "web0"`、`start: "index.html"` 与初始 `MODE_PET` 窗口参数；
   - 展示纯 JS 开发体验：同目录放有 `pluginBuild.js` 生成的 `web0.window.js`、`web0.tray.js` JSDoc 存根，无需构建步骤即被客户端 `app://` / `file://` 原生加载。
2. 电子宠物主页面 `pet.js`（严格遵守 `./skill/js.md`）：
   - 按需导入：`import { open, bounds, boundsSet, dragStart, acceptEventsSet, cap, MODE_PET, MODE_NORMAL } from 'web0:window'` 与 `import { create as trayCreate, menuSet, onClick } from 'web0:tray'`；
   - 展示透明 Canvas/SVG 宠物动画悬浮于桌面，支持两种拖拽体验：拖拽身体区域走 CSS `-webkit-app-region: drag`，功能按钮标 `no-drag`，长按特定部位走程序化 `dragStart`；
   - 展示鼠标穿透与托盘联动：托盘菜单切换「穿透模式（`acceptEventsSet(win, false)`） / 互动模式」、「打开设置窗口（`open({ url: 'setting.html', mode: MODE_NORMAL })`）」、「喂食动画」、「退出」；
   - 在不支持穿透或置顶的平台上调用 `cap()` 预先判断，或演示拒绝报错时的友好提示处理。
3. 验证多窗口与单渲染线程行为：点击托盘打开第二个设置窗口，两窗口通过 `BroadcastChannel` 或共享状态通信，同时重计算示例演示放进 Web Worker 或 Rust `spawn_blocking` 以保证两个窗口 60fps 流畅动画不卡顿。
4. 顺带验证 `--watch` 开发工作流：修改随演示提供的示例插件 Rust 代码时，`bun script/pluginBuild.js --watch` 自动重编并重启演示客户端。

## 三、测试

- 客户端以测试模式启动 `./example/pet/client.json`：验证 `web0:window` 与 `web0:tray` 正常导入、`cap()` 返回符合当前宿主机平台、创建第二个窗口、移动边界后 `bounds()` 读回一致、关闭子窗口与退出主窗口时进程干净退出。
- 人工/截屏验收：macOS 上桌面壁纸透过宠物透明背景完整可见，拖动丝滑，托盘菜单可控。

## 四、相对参考路径

- `./example/pet/client.json`
- `./example/pet/pet.js`
- `./script/pluginBuild.js`

## 五、验收标准与执行命令

- `web0 ./example/pet/client.json` 正常启动并跑通全套交互与自动化端到端断言。
