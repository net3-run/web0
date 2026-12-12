# 1306 端到端演示：电子宠物与多窗口

目标包: 根工作区
目标文件: ./app/pet/main.js, ./app/pet/index.html, ./app/pet/pet.js
前置依赖: 1303, 1304, 1305, 1604

### 实现记录

- 新增演示工程 `app/pet/`：`main.js` 是入口与配置（`keepAlive(true)` 保活、宠物窗口 `MODE_PET`、设置窗口 `MODE_NORMAL`、消息通道应答 `settings`/`settings-close`/`feed`/`quit`）；`pet.js` 是透明 Canvas 宠物（pointer 拖拽调 `move(x, y)`，平台无 `move` 时回退 `drag()`；`shapeSet` 切穿透，`mousemove` 里用 canvas alpha 命中切回互动；控制条经 `postHost` 发消息；`onMsg('feed')` 播喂食动画）；`index.html` 是透明页面与设置面板。
- 自测（`--test app/pet/main.js --selftest`）全部通过：宠物是第一窗口；页面 `open` 为 `undefined`；`cap` 对象按平台给 `move`/`transparent`；设置窗口 `boundsSet` 后 `bounds` 读回一致（980,430,280,200）；页面→主脚本（`feed`）与主脚本→页面（`feed`）各往返一次；关掉设置窗口进程仍在（`PET_STILL_ALIVE`）；`quit` 后 `exit(0)` 干净退出。
- 顺带修掉两个真缺陷：`AppPageUrl` 把相对 URL 的 `?query`/`#fragment` 编进路径（`index.html%3Fselftest`）；窗口最小尺寸在创建与 `boundsSet` 时用全局 400×300 顶掉显式小尺寸（现按 ask/config 的 `min_size`）。
- 阻塞：托盘建在主脚本这件事当前架构做不到——主脚本的 `ModuleLoader` 只服务内置模块，不 import 插件模块（页面/worker 才可以），`loadPlugin(['tray'])` 之后主脚本无法 `import 'web0:tray'`。转新卡 1609。托盘保活 ABI 入口仍按交接报告第八节待拍板。
- 本轮未含：两页 `BroadcastChannel` 通信与 Worker 重计算示例。
- 设置窗口改为独立 `settings.html` + `settings.js`，只渲染设置面板，不再复用宠物页和控制条；设置窗口 grant 收窄为 `msg:host`，不再需要 `win:shape`。
- 主脚本用 `on(['closed'], ...)` 清空设置窗口句柄，标题栏关闭后也能再次打开；`settings-close` 不再手工清空，靠 closed 事件收口。
- 主脚本新增 `opening` 标志，设置窗口打开期间忽略重复 `settings` 消息；selftest 同一 tick 连发两条只打开一个窗口。
- `pet.js` 拖拽只接受主键与 `isPrimary`，pointerdown 用 `screenX - clientX` 重算窗口原点；`onMove` 改同步，passthrough 命中检测按 100ms 节流；删除 `onMsg('mode')` 死订阅。
- selftest 新增 `PET_SETTINGS_PAGE` / `PET_SETTINGS_GONE` 标记，保留 `PET_SETTINGS_BOUNDS true true`、`PET_STILL_ALIVE`、`PET_FEED`、`PET_PAGE_FED`、`PET_MAIN_DONE`。
- 主脚本托盘接通 1609：`await loadPlugin(['tray'])` 之后用 `await import('web0:tray')` 取 `create`/`iconSet`/`menuSet`/`onClick`/`rm`。这里必须是按需动态导入：静态 `import` 在模块实例化时解析，早于顶层 `await loadPlugin` 的求值，只会得到「the startup script did not load the plugin tray」；与 1609 卡的「按需导入」一致，不是 1609 的缺陷。
- 托盘图标是 16×16 RGBA 圆点（宠物色，四角透明）；菜单为「鼠标穿透」（`checked` 表示当前状态）、「设置」、「喂食」、分隔线、「退出」。`onClick` 按菜单 id 路由：切穿透用 `send(pet, 'mode', { passthrough })` 通知页面并重设菜单勾选；设置复用一个 `settingsAsk()`（与页面消息共用单窗口守卫）；喂食 `send(pet, 'feed', { berries: 1 })`；退出与页面 `quit` 消息、selftest 共用 `appQuit()`：`rm(tray)` → `PET_TRAY_RM` → `PET_MAIN_DONE` → `exit(0)`。
- `pet.js` 恢复 `onMsg('mode')`：按 `data.passthrough` 调 `setPassthrough`；控制条切模式后 `postHost('mode')`，主脚本只更新托盘勾选、不回发页面，避免回声。
- 双页 `BroadcastChannel('web0-pet')`：宠物页每 250ms 发心跳（穿透/喂食状态），设置页显示状态并回 pong 计数；宠物页收到首个 pong 打 `PET_BC_PONG`，设置页首个心跳打 `PET_BC_STATUS`。两个页面在 `pagehide` 关闭 channel：不关时单进程退出会停在「host thread stopped」之后、渲染进程不结束（实测 watchdog 杀，exit 137）；关闭后 `exit(0)` 干净。
- 新增 `app/pet/worker.js`（module worker，`self.onmessage` 求 1..n 的和）；页面用 `new Worker('worker.js', { type: 'module' })` postMessage 小任务，收到结果打 `PET_WORKER_OK`。**当前引擎的单进程构建无法启动 Worker**：任何 `new Worker` 都在 DedicatedWorker 线程触发 CHECK/SIGTRAP，classic/module、`app:`/`blob:`/`data:` 脚本、有无 `--test` 均复现；主脚本加 `--worker` 打开示例即 exit 133。因此默认关闭，selftest 打 `PET_WORKER_SKIP`，本卡仍缺 `PET_WORKER_OK`，待引擎修复 Worker 线程后打开（`web0 app/pet/main.js -- --worker`）。
- selftest 本轮新增 `PET_TRAY_CREATED`、`PET_TRAY_MENU`、`PET_BC_PONG`、`PET_TRAY_RM`、`PET_WORKER_SKIP`；退出改为 4600ms 直接调用 `appQuit()`（托盘菜单同一函数），保留 `PET_SETTINGS_BOUNDS true true`、`PET_STILL_ALIVE`、`PET_FEED`/`PET_PAGE_FED`、`PET_MAIN_DONE`。`/tmp/web0_e2e/run2.sh /Users/z/git/ui/web0/app/pet 60 -- --selftest` 本次 exit=0，无 Uncaught/TypeError，无残留进程；唯一未达成的标记是 `PET_WORKER_OK`。保活 ABI 入口仍按交接报告第八节待拍板。

## 一、闭环目标

提供完整的端到端电子宠物桌面演示工程：入口是一个主脚本，由它创建宠物窗口并接管托盘；宠物页面 `import { self, move, shapeSet } from 'web0:window'` 拖拽自己。综合验证无边框、透明渲染、置顶、不进任务栏/Dock、CSS 与程序化拖拽、动态鼠标穿透切换、系统托盘控制、多窗口与页面和主脚本之间的消息，并核实全套工具链开发流。

## 二、核心设计与规范要求

1. 示例入口 `main.js` 自己就是配置：
   - `import { loadPlugin } from 'web0:app'`，`await loadPlugin(['tray'])`；`window` 是内置模块，不用声明；
   - 入口就是 `main.js`，窗口的形态全部由主脚本决定。
2. 主脚本 `main.js`（严格遵守 `./skill/js.md`）：
   - `import { open, MODE_PET, MODE_NORMAL, onHostMsg } from 'web0:window'`，托盘同样按需导入；
   - 创建宠物窗口 `open({ url: "index.html", mode: MODE_PET, cap_li: ["win:read", "win:write", "win:shape", "msg:host"] })`，`win:shape` 是为了演示页面自己切穿透；
   - 托盘的建立与菜单在主脚本里：切换「穿透模式」与「互动模式」时用 `send` 通知页面，打开设置窗口（`MODE_NORMAL`），喂食动画，退出；
   - 在不支持穿透或置顶的平台上用 `cap()` 预先判断，或演示被拒绝时的友好提示；
   - 托盘图标在，应用就常驻（1604 的保活）：关掉设置窗口不影响宠物，托盘菜单「退出」才结束进程。
3. 宠物页面 `pet.js`：
   - `import { self, move, onMsg, shapeSet } from 'web0:window'`；
   - 透明 Canvas/SVG 宠物动画悬浮于桌面。拖拽按 1303 第 5 条的写法：`pointerdown` 里 `setPointerCapture`，`pointermove` 里算 `screenX - clientX`，调 `move(self(), [x, y])`；`cap().move` 为假的平台改成 `drag(self())`。功能按钮不参与拖拽，靠自己的 `pointerdown` 阻止冒泡；
   - 收主脚本的消息切穿透：`shapeSet(self(), { accept_events: false, forward_mouse: true })`。macOS 上页面在透传期间仍收到 `mousemove`，用 `document.elementFromPoint` 或宠物 canvas 的 alpha 判断指针是否回到宠物身上，回来就 `accept_events: true`，离开再切回透传；Windows 与 Linux 的第一版用托盘菜单切。演示没有 `win:create` 时 `open` 是 `undefined`。
4. 验证多窗口与单渲染线程行为：托盘打开第二个设置窗口，两个页面用 `BroadcastChannel` 通信，页面与主脚本用 `send` / `postHost` 通信；重计算示例放进 Web Worker 或 Rust `spawn_blocking`，两个窗口 60fps 流畅动画不卡顿。
5. 顺带验证 `--watch` 开发工作流：修改随演示提供的示例插件 Rust 代码时，`bun script/pluginBuild.js --watch` 自动重编并重启演示客户端。

## 三、测试

- 客户端以 `--test ./app/pet/main.js` 启动：验证主脚本建出的宠物窗口是第一个窗口；`cap()` 返回符合当前宿主机平台；页面上 `open` 是 `undefined`；主脚本开第二个窗口，移动边界后 `bounds()` 读回一致；页面与主脚本的消息各往返一次；关掉设置窗口进程不退，托盘「退出」后进程干净退出。
- 人工或按窗口截屏验收（只截 web0 自己的窗口）：macOS 上桌面壁纸透过宠物透明背景完整可见，拖动丝滑，托盘菜单可控。
- 透传：鼠标移到宠物旁边的透明区域，点击落到下面的应用；移回宠物身上，`mousemove` 让页面切回互动，能拖动。

## 四、相对参考路径

- `./app/pet/main.js`
- `./app/pet/main.js`
- `./app/pet/pet.js`
- `./script/pluginBuild.js`

## 五、验收标准与执行命令

- `web0 ./app/pet/main.js` 正常启动并跑通全套交互与自动化端到端断言。
