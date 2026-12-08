# 1306 端到端演示：电子宠物与多窗口

目标包: 根工作区
目标文件: ./app/pet/client.json, ./app/pet/main.js, ./app/pet/index.html, ./app/pet/pet.js
前置依赖: 1303, 1304, 1305, 1604

## 一、闭环目标

提供完整的端到端电子宠物桌面演示工程：入口是一个主脚本，由它创建宠物窗口并接管托盘；宠物页面完全不写 import，靠默认注入的全局 `web0` 拖拽自己。综合验证无边框、透明渲染、置顶、不进任务栏/Dock、CSS 与程序化拖拽、动态鼠标穿透切换、系统托盘控制、多窗口与页面和主脚本之间的消息，并核实全套工具链开发流。

## 二、核心设计与规范要求

1. 示例清单 `client.json`（由 `web0.nt` 生成）：
   - `plugin_li: ["tray"]`。`window` 是内置模块，不用写；
   - `start: "main.js"`，入口是脚本；
   - 不写 `window`，窗口的形态全部由主脚本决定。
2. 主脚本 `main.js`（严格遵守 `./skill/js.md`）：
   - `import { open, MODE_PET, MODE_NORMAL, onHostMsg } from 'web0:window'`，托盘同样按需导入；
   - 创建宠物窗口 `open({ url: "index.html", mode: MODE_PET, cap_li: ["win:read", "win:write", "win:shape", "msg:host"] })`，`win:shape` 是为了演示页面自己切穿透；
   - 托盘的建立与菜单在主脚本里：切换「穿透模式」与「互动模式」时用 `send` 通知页面，打开设置窗口（`MODE_NORMAL`），喂食动画，退出；
   - 在不支持穿透或置顶的平台上用 `cap()` 预先判断，或演示被拒绝时的友好提示；
   - 托盘图标在，应用就常驻（1604 的保活）：关掉设置窗口不影响宠物，托盘菜单「退出」才结束进程。
3. 宠物页面 `pet.js`：
   - 不写 import，直接用 `web0.window`：`const { self, dragStart, onMsg, shapeSet } = web0.window`；
   - 透明 Canvas/SVG 宠物动画悬浮于桌面。两种拖拽：拖拽身体区域走 CSS `-webkit-app-region: drag`，功能按钮标 `no-drag`；长按特定部位走程序化 `dragStart(self())`；
   - 收主脚本的消息切穿透（`shapeSet(self(), { accept_events: false })`），并演示没有 `win:create` 时 `web0.window.open` 是 `undefined`。
4. 验证多窗口与单渲染线程行为：托盘打开第二个设置窗口，两个页面用 `BroadcastChannel` 通信，页面与主脚本用 `send` / `postHost` 通信；重计算示例放进 Web Worker 或 Rust `spawn_blocking`，两个窗口 60fps 流畅动画不卡顿。
5. 顺带验证 `--watch` 开发工作流：修改随演示提供的示例插件 Rust 代码时，`bun script/pluginBuild.js --watch` 自动重编并重启演示客户端。

## 三、测试

- 客户端以 `--test ./app/pet/client.json` 启动：验证主脚本建出的宠物窗口是第一个窗口；`cap()` 返回符合当前宿主机平台；页面上 `web0.window.open` 是 `undefined`；主脚本开第二个窗口，移动边界后 `bounds()` 读回一致；页面与主脚本的消息各往返一次；关掉设置窗口进程不退，托盘「退出」后进程干净退出。
- 人工或按窗口截屏验收（只截 web0 自己的窗口）：macOS 上桌面壁纸透过宠物透明背景完整可见，拖动丝滑，托盘菜单可控。

## 四、相对参考路径

- `./app/pet/client.json`
- `./app/pet/main.js`
- `./app/pet/pet.js`
- `./script/pluginBuild.js`

## 五、验收标准与执行命令

- `web0 ./app/pet/client.json` 正常启动并跑通全套交互与自动化端到端断言。
