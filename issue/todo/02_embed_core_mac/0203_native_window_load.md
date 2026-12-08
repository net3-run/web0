# 0203 原生窗口与页面加载：本地文件或网址

目标包: embed
目标文件: ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/web_delegate.h, ./embed/client/web_delegate.cc, ./embed/client/config.h, ./embed/client/config.cc, ./embed/platform/mac/window_mac.mm
前置依赖: 0202

## 一、闭环目标

`web0 <路径或网址>` 打开一个没有工具栏的原生窗口并加载页面；不带参数时读可执行文件旁边的 `client.json`。渲染、输入法、快捷键与焦点在 macOS 上逐项验证。

## 二、核心设计与规范要求

1. 窗口照 content_shell 的做法：`views::Widget` 承载 `WebContentsView`，样板是 `content/shell/browser/shell.cc` 与它的平台委托。合成走 IOSurface 加 CAMetalLayer 加 Dawn Metal。首次创建 `WebContents` 之前初始化 `display::ScopedNativeScreen`。
2. 界面只有内容区，没有地址栏、书签与标签页。`window.open` 与 `target=_blank` 默认打开新窗口，配置里可以关掉。
3. 配置文件 `client.json`，用 `base::JSONReader` 解析，字段：
   - `name`：客户端名，进 User-Agent。
   - `start`：相对配置文件的本地路径，或一个网址。
   - `app`：映射成 `app://` 的本地目录（0205）。
   - `plugin_li`：插件名称或库路径列表。写插件名按 `<可执行文件目录>/plugin/<名字>/libweb0_<名字>.<后缀>` 查找（Windows 无 `lib` 前缀，iOS 为随包 framework）；写路径则相对 `client.json`。
   - `plugin_scheme`：ESM 按需导入的协议名，默认 `web0`（页面以 `import { ... } from 'web0:<插件>'` 导入，不向 `globalThis` 挂全局命名空间）。
   - `origin_li`：允许导入插件的来源列表。
   - `window`：尺寸、全屏、无边框。
   命令行参数优先于配置。
4. 本地文件走 `file://` 直接加载，默认遵守 Chromium 的同源策略，页面不能 `fetch` 别的本地文件。要当站点用就走 0205 的 `app://`。
5. HiDPI 与屏幕变化不需要客户端参与：`RWHVCocoa` 自己监听通知并推给 Blink。不要另写同步逻辑，重复通知会造成双重缩放。
6. macOS 上按 `RWHVCocoa` 的入口逐项验证：中文输入法的候选、删除与上屏；Cmd+C、V、X、A、Z；点击与 Tab 切换焦点；双指滚动。
7. `WebContentsDelegate` 接住加载失败、渲染器无响应与崩溃后的恢复、全屏、鼠标锁。
8. 多窗口：每个窗口一个 `WebContents`，共享同一个 `BrowserContext` 与单 host，这是 0202 退出顺序的前提。

## 三、测试

- 三种启动各一例：本地文件、网址、只有配置文件。
- 加载含 CSS 动画与输入框的页面，人工或截屏验证清晰度与 Retina；切换外接显示器分辨率后缩放仍正确。
- 测试模式 `--test <html>`：页面把结果写到标准输出，脚本比对，供后续各卡做端到端验证。

## 四、相对参考路径

- `./engine/src/content/shell/browser/shell.cc`
- `./engine/src/content/shell/browser/shell_platform_delegate_mac.mm:129`
- `./engine/src/ui/display/screen.h:269`
- `./engine/src/content/browser/web_contents/web_contents_view_mac.mm:494`
- `./engine/src/content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm:2087`
- `./engine/src/content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm:2142`
- `./engine/src/content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm:2896`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_mac.mm:672`

## 五、验收标准与执行命令

- macOS arm64 客户端：三种启动都出画面，60fps 滚动无明显掉帧，中文输入可上屏，Cmd+C/V 可用。
