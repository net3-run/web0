# 1303 窗口插件：web0:window 与形态预设

目标包: web0_plugin_window
目标文件: ./crate/builtin/window/Cargo.toml, ./crate/builtin/window/src/lib.rs, ./crate/builtin/window/src/preset.rs
前置依赖: 0308, 0309, 1302, 1603

## 一、闭环目标

交付内置模块 `web0:window`（保留名，以 `import { open } from 'web0:window'` 使用，不用配置，只在桌面平台存在）。主脚本用它创建任意形态的窗口；应用页面默认就能移动、最小化、改自己的窗口。接口是纯函数加不透明句柄：预设常量管常见形态，布尔开关管个别差异，平台不支持就拒绝并说明原因。拖拽由页面自己的 pointer 事件加 `move` 完成，模块里没有 `dragStart`，也没有 `-webkit-app-region`。

## 二、核心设计与规范要求

1. 形态是预设常量加正交开关，用数值常量不用魔法字符串（`./skill/js.md`）：
   - `MODE_NORMAL`：带装饰，可缩放，进任务栏；
   - `MODE_FRAMELESS`：无装饰；
   - `MODE_TRANSPARENT`：无装饰加透明背景；
   - `MODE_TOOL`：工具窗，无装饰、置顶、不进任务栏；
   - `MODE_PET`：无装饰、透明、置顶、不进任务栏，电子宠物与悬浮挂件用；
   - `MODE_FULLSCREEN`：全屏。

   开关都是可选的布尔值，写了就覆盖预设：`decorated`、`transparent`、`on_top`、`skip_taskbar`、`resizable`、`focusable`、`accept_events`（`false` 即鼠标穿透）。互相冲突的组合（Windows 上可缩放加透明，`./engine/src/ui/views/widget/widget.h:365`，见 1304）在创建时拒绝。
2. 窗口类别 `trust`：`TRUST_APP`（默认）或 `TRUST_WEB`，含义与限制见 1602 第 6 条。`url` 是相对 `app` 目录的路径，或一个完整网址。
3. `open(opts) -> Promise<Own<Win>>`，只在桌面平台导出。`opts` 除了 `mode`、`trust`、`url`，还有第 1 条的七个开关，以及：`width`、`height`、`x`、`y`、`min_width`、`min_height`、`max_width`、`max_height`、`center`、`title`、`icon`、`background`、`show`、`parent`、`nav`、`cap_li`。`nav` 是 `NAV_EXTERNAL`（默认）、`NAV_DENY`、`NAV_ALLOW` 之一，含义见 1602 第 6 条。类别与去向都是封闭的枚举，所以和预设一样用数值常量。请求了当前平台不支持的形态时拒绝，消息点名是哪一个开关、为什么。启动脚本用它建初始窗口，透明、无边框、置顶这些形态就在 `opts` 里。
4. 句柄与纯函数。`Win` 实现 `Resource`（0304），页面只能拿到 `self()` 给的自己的窗口。名字里 `bounds` 是矩形的固定说法，`accept_events` 沿用 Chromium 的字段名，这两处保留复数，其余不带复数：
   - `self()`：本上下文所属窗口的句柄，同步，同一上下文里是同一个对象；
   - `close(win)`；
   - `bounds(win)` 与 `boundsSet(win, [x, y, width, height])`：内容区的矩形，`x`、`y` 是内容区左上角在屏幕上的位置，单位是 CSS 像素；
   - `move(win, [x, y])`：只改内容区原点，热路径，坐标与 `bounds` 同一套；
   - `drag(win)`：启动一次系统原生的窗口移动，只给没有 `move` 的平台（Wayland）用；有 `move` 的平台也可以调，但页面默认不用；
   - `set(win, opts)`：一次往返改边界、标题与多个开关（1605）；
   - `show(win)`、`hide(win)`、`minimize(win)`、`maximize(win)`、`restore(win)`、`focus(win)`；
   - `shapeSet(win, opts)`：运行期切换 `transparent`、`on_top`、`skip_taskbar`、`accept_events`、`forward_mouse`、`decorated`；
   - `on(win, kind, cb)`：`kind` 是 `ready`、`move`、`resize`、`focus`、`blur`、`show`、`hide`、`close`（可以阻止）、`closed`、`unresponsive`、`title` 之一。回调经 0304 的 `v8::Private` 私有槽挂在 `win` 上防环，返回取消函数；
   - `cap()`：同步，平台能力表，含 `move`、`drag`、`ignore_mouse`、`forward_mouse`、`multi_window`、`transparent`、`on_top` 等。
5. 拖拽的写法由模块文档给出，页面自己实现：
   ```js
   import { self, move } from 'web0:window'

   const win = self()
   const bar = document.querySelector('#bar')
   bar.addEventListener('pointerdown', (e) => {
     if (e.button !== 0) return
     bar.setPointerCapture(e.pointerId)
     const grab_x = e.clientX
     const grab_y = e.clientY
     const on_move = (ev) => {
       move(win, [ev.screenX - grab_x, ev.screenY - grab_y])
     }
     const on_end = (ev) => {
       bar.removeEventListener('pointermove', on_move)
       bar.removeEventListener('pointerup', on_end)
       bar.removeEventListener('pointercancel', on_end)
       if (bar.hasPointerCapture(ev.pointerId)) bar.releasePointerCapture(ev.pointerId)
     }
     bar.addEventListener('pointermove', on_move)
     bar.addEventListener('pointerup', on_end)
     bar.addEventListener('pointercancel', on_end)
   })
   ```
   `move` 不 `await`：宿主对同一个窗口的写入只留最后一条，UI 线程每次手势只做一次 `setFrame`。手柄上写 `touch-action: none` 与 `user-select: none`。`screenX - clientX` 是内容区原点，窗口移动后下一次事件会给出新的值，公式自校正。
   平台没有 `move`（`cap().move` 为假）时换成一次原生移动：`pointerdown` 里调 `drag(win)`，之后不再监听 `pointermove`，系统自己跟手。
6. 透明不等于透传。透明背景仍然接收点击；要透传就 `shapeSet(win, { accept_events: false })`。`forward_mouse: true` 让页面在透传期间仍收到 `mousemove`，应用用它判断指针是否回到不透明的元素或像素上，再 `accept_events: true`。逐像素的 alpha 判定由应用自己算（`elementFromPoint` 或 canvas 的 `getImageData`），客户端不读合成后的像素。macOS 支持 `forward_mouse`；Windows 的第一版不做，Linux 没有；应用在这些平台上用托盘或快捷键切回互动模式。
7. 页面与主脚本互发消息：`send(win, channel, data)`（主脚本发给页面）、`onMsg(win, channel, cb)`（页面收）、`postHost(channel, data)`（页面发给主脚本）、`onHostMsg(channel, cb)`（主脚本收，回调收到发送窗口的句柄与数据，即 `cb(win, data)`）。数据经结构化克隆，只传可克隆的值。页面侧需要 `msg:host`。
8. 默认能力是 `win:read` 与 `win:write`（1602），所以页面不用任何配置就能 `move(self(), [x, y])` 与 `minimize(self())`。`open`、`shapeSet`、操作别的窗口与消息要显式授予。函数对象按能力裁剪（1603），页面拿不到的函数是 `undefined`。
9. `ready` 的含义是窗口创建完成，并且首个文档加载完成（`DocumentOnLoadCompletedInPrimaryMainFrame`，`./engine/src/content/public/browser/web_contents_observer.h:481`）。`show: false` 的窗口由主脚本在 `ready` 之后自己 `show`；透明窗口默认先建后显，避免先出一帧底色。
10. 移动端没有这个模块：`web0:window` 是 `undefined`，`web0:window` 的导入被拒绝，能力表里 `multi_window`、`move`、`drag`、`ignore_mouse` 都是假。启动脚本用 `load(url)` 决定唯一的视图加载什么（1603、1604）。
11. 通过 0309 `script/pluginBuild.js` 编译，产出带完整 JSDoc 的 `web0:window.js` 存根。存根供 `import ... from 'web0:window'` 使用（1603），里面带一段第 5 条的拖拽示例。

## 三、测试

- 假宿主测试 `cargo test -p web0_plugin_window`：预设展开成开关的组合；冲突组合被拒绝；`Win` 资源释放；`set` 的批量参数；`move` 的坐标与 `bounds` 一致；`NotAllowed` 到 JS `Error` 的转换；移动端不导出 `open`。
- 端到端（macOS 客户端 `--test <入口>`，经主脚本）：主脚本开一个 `MODE_PET` 窗口与一个 `MODE_NORMAL` 窗口；页面里不写 import 就用第 5 条的代码拖动窗口与最小化自己，窗口跟手且松手后停在最后的位置；`send` 与 `onMsg` 往返一次，主脚本的 `onHostMsg` 回调里能认出是哪个窗口发来的；关闭后句柄二次操作报 `resource closed`。
- 透传：宠物页 `shapeSet(self(), { accept_events: false, forward_mouse: true })` 之后点在透明背景上的鼠标落到下面的窗口；指针移到不透明像素上时页面收到 `mousemove`，切回 `accept_events: true` 后能拖动。
- Wayland（`cap().move` 为假、`cap().drag` 为真）：第 5 条的代码走 `drag(self())`，窗口随系统移动。
- 页面没有 `win:create` 时 `open` 是 `undefined`；显式授予后能开窗，给新窗口的能力超出自己的范围时被拒绝。
- 模拟没有多窗口能力的平台：`MODE_PET` 明确拒绝，不静默降级；`move` 在该平台拒绝并说明原因。

## 四、相对参考路径

- `./crate/sdk/plugin/src/lib.rs`
- `./script/pluginBuild.js`
- `./engine/src/ui/views/widget/widget.h:243`
- `./engine/src/ui/views/widget/widget.h:265`
- `./engine/src/ui/views/widget/widget.h:365`
- `./engine/src/content/public/browser/web_contents_observer.h:481`

## 五、验收标准与执行命令

- `bun script/pluginBuild.js` 构建 `plugin_window` 通过并生成 `web0:window.js`，`cargo test -p web0_plugin_window` 全绿，客户端端到端用例全过。
