# 0204 嵌入方必须实现的界面处理

目标包: embed
目标文件: ./embed/client/permission.h, ./embed/client/permission.cc, ./embed/client/file_dialog.h, ./embed/client/file_dialog.cc, ./embed/client/clipboard.h, ./embed/client/clipboard.cc, ./embed/client/config.h, ./embed/client/config.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/browser_client.h, ./embed/client/browser_client.cc, ./embed/client/browser_main_parts.cc, ./embed/client/profile.h, ./embed/client/profile.cc, ./embed/platform/native_window.h, ./embed/platform/mac/window_mac.h, ./embed/platform/mac/window_mac.mm, ./embed/platform/mac/menu_mac.mm, ./patch/rule/singleProcess.js, ./patch/patch.test.js, ./embed/BUILD.gn
前置依赖: 0203, 0206

## 一、闭环目标

`//content` 把需要界面的决定都交给嵌入方，自己一样界面也不带。客户端给出极简的一套：权限、剪贴板、拖放、文件选择与缩放，全是平台无关的代码，五个平台共用；右键菜单、JS 对话框与查找不做界面，页面要什么自己在页面里做。`clipboard`、`drag-drop`、`file-dialog`、`macos-private-api` 四个 Core 特性在这里落地。

## 二、核心设计与规范要求

1. 权限：嵌入方的权限委托 `Permission` 装在 `Profile` 上，在 `CreateBrowserContextServices` 之前建好。判定不在本卡：委托是薄壳，把枚举翻成名字交给 0206 的策略引擎。不弹提示。`getUserMedia` 不经过权限委托，161 里它总是走到 `WebContentsDelegate::RequestMediaAccessPermission`；设备名走 `CheckMediaAccessPermission`。两个入口问的是同一张表，麦克风与摄像头各问各的名字，fenced frame 一律拒绝。请求的流不是设备自己的（标签页、桌面、屏幕捕获）时一律拒绝，打一行日志，页面得到 `NotAllowedError`：没有面板说捕获哪一块，策略放行 `display-capture` 也一样。
2. JS 对话框不做界面。`Window::ShouldSuppressDialogs` 回真，`//content` 自己回答，不等嵌入方，DevTools 的处理器在场也一样：`alert` 立即返回，`confirm` 得 `false`，`prompt` 得 `null`；带用户手势的离开确认在同一条路上直接放行。客户端没有 `JavaScriptDialogManager`，也没有面板，窗口销毁时没有要收的东西。Electron 与移动端的 WebView 缺省也如此（总纲第八节第 34 条）。
3. 右键菜单不做。客户端不实现 `GetWebContentsViewDelegate`，右键就没有菜单；页面要自己的菜单就处理 `contextmenu` 事件并调 `preventDefault()`，不处理的页面上右键没有反应（总纲第八节第 35 条）。剪切、复制、粘贴、全选走菜单栏的 Edit 与它们的快捷键。
4. 文件选择：两条路都收在客户端里，平台代码为零，面板是 Chromium 的 `ui::SelectFileDialog`。
   - `<input type=file>` 走 `WebContentsDelegate::RunFileChooser`：`file-dialog` 开时弹系统面板，关时页面得到「没有选中」，日志一行。一个窗口一次一个请求，新的来了，旧的按取消结束，面板随请求一起收起：平台的对话框在最后一个引用放开时关掉它开着的面板。
   - File System Access 的 `showOpenFilePicker` 一族不经过这个入口，`//content` 自己建 `ui::SelectFileDialog`。客户端在主循环前给进程装一个 `SelectFileDialogFactory`（`InstallFileDialog`），所有文件面板从它出：测试模式与特性关闭时只写一行日志、回「没有选中」，其余交平台的面板。
   - `accept` 照 Blink 给的解析（`CollectAcceptTypes`，小写，MIME 类型在前、扩展名在后，带参数的 MIME 类型 Blink 不收）：扩展名去掉点；MIME 类型问引擎的 `net::GetExtensionsForMimeType`，`image/*` 这样的通配也认，与 content_shell 同一个做法。全部扩展名放进一组，面板上另有全部文件；一组里重复的扩展名面板自己去掉。目录上传把目录下的全部文件交给页面，读盘在阻塞线程池。
5. 剪贴板：`clipboard` 开时用系统剪贴板，什么都不装。关时在主循环前装一份内存里的（`InstallClipboard`）：页面读到的是本进程写进去的，系统剪贴板既不读也不写。
6. 拖放：`drag-drop` 开时页面与别的应用之间能拖入拖出；关时 `BrowserClient::IsDragAllowedByPolicy` 与 `Window::CanDragEnter` 一律回绝：前者管页面发起的拖动出不出页面，后者对进入页面的每一个拖动都问（页面自己发起的也算），外部拖进来的进不了页面。
7. 缩放：`WebContentsDelegate` 没有这一项入口，它是菜单命令（0203 的菜单）。实际大小、放大、缩小在 View 下，动作落在 `Web0Window` 上，经 `NativeWindow::Observer::ZoomAsked` 到 `Window`，在 Blink 的预设档位里走上一档与下一档，⌘0 回到 100%，`devicePixelRatio` 跟着变。查找不做界面：⌘F 不在菜单里，`WebContents::Find` 留给以后的 JS 接口。
8. `macos-private-api` 是客户端自己的签名与授权选择，不透传任何上游包。加载第三方签名的插件库时，macOS 的 Hardened Runtime 还要求 `disable-library-validation` 授权，Chromium 树里没有现成做法，打包时处理（1203）。
9. 四个特性都是 Core：只改 `embed/`，不动上游。
10. 嵌入方没实现的委托，`//content` 的默认行为多半是静默忽略。逐个核对默认行为，不把“没反应”当成“已实现”：右键与对话框就是核过之后有意留空的。
11. 单进程的两个上游崩溃，补丁在 `patch/rule/singleProcess.js`，三条规则。Mac 的摄像头与音频服务要一个带 CFRunLoop 的线程，单进程下这个线程在 `UtilityProcessHost` 里起，没有界面线程的泵，第一次枚举摄像头就 CHECK。音频服务活在界面线程的序列存储里，比 `SystemMonitor` 活得久，析构时不能再去找它。
12. 没接的：客户端没有装 `PlatformNotificationService`，`Notification.permission` 恒为 `denied`，`new Notification` 无效。这是能力的缺口，等它的卡，不是策略的问题。
13. 这张卡结束时 `embed/platform/` 下只有 `native_window.h` 一个接口，比 0203 多的只有 `ZoomAsked`。界面层的代码都在 `embed/client/`，里面没有平台的条件编译（总纲第三节第 11 条）。

## 三、测试

- 补丁测试 18 个（`bun test patch/patch.test.js`），规则各有命中与不命中的用例。
- 端到端，客户端 `--test`，每一项退出码都是 0：
  - 权限：默认全部 `denied`；显式请求被拒时日志各一行（geolocation、notifications、midi-sysex、设备）。放行后的两条路（`getUserMedia` 真开设备）没有跑，自动化测试不开真实的摄像头与麦克风。
  - 屏幕捕获：规则放行 `display-capture` 的页面上点按钮，`permissions.query` 是 `granted`，`getDisplayMedia` 得到 `NotAllowedError`，日志一行 `web0: a stream of another page or of the screen is not for a page: <来源>`。
  - 对话框：可信的点击之后 `alert` 返回，`confirm` 得 `false`，`prompt` 得 `null`，页面在 5 毫秒内拿到三个结果，窗口上没有面板；同一个页面带着用户手势点了链接，直接到了新页面，没有离开确认的面板。
  - 右键：不处理右键的页面上，段落与输入框里的右键都没有菜单，窗口上没有面板，页面照样收到三次 `contextmenu`；自己处理的页面弹出它的菜单。
  - 文件选择：`<input type=file>`、目录上传、`showOpenFilePicker` 三种点击，日志各一行（`open image/* .png`、`upload folder`、`open`），页面都收到取消。十一种 `accept` 各点一次（通配的类型、精确的类型、点开头的扩展名、带参数的 MIME 类型、没有 `accept`、`*/*`），引擎给的扩展名列表对过一遍，用的是临时加的日志，验完即删。
  - 缩放：菜单项让 `devicePixelRatio` 走 2.000、2.200、2.500、2.200、2.000、1.800、2.000；读出来的 Edit 与 View 菜单里没有查找项。
  - 剪贴板：`clipboard` 开时测试里不碰系统剪贴板；关时的读写在特性关闭的构建里验证（见第五节）。
- 手段：可信的输入由调试器在页面视图上合成 `NSEvent` 的鼠标事件，只作用于测试客户端，不取焦点，窗口不在当前桌面上也行。
- 没有自动化、留给手工验收的：真实的拖放，系统剪贴板的读写，全屏，真的按快捷键。
- 构建与依赖：`bun script/build.js` 退出码 0，`gn check //web0:web0_client` 通过，客户端的文件没有告警。

## 四、相对参考路径

- `./engine/src/content/public/browser/web_contents_delegate.h:273`
- `./engine/src/content/public/browser/web_contents_delegate.h:391`
- `./engine/src/content/public/browser/web_contents_delegate.h:516`
- `./engine/src/content/public/browser/web_contents_delegate.h:677`
- `./engine/src/content/public/browser/web_contents_delegate.h:691`
- `./engine/src/content/public/browser/content_browser_client.h:347`
- `./engine/src/content/public/browser/content_browser_client.h:419`
- `./engine/src/content/public/browser/web_contents_view_delegate.h:80`
- `./engine/src/content/browser/web_contents/web_contents_impl.cc:9973`
- `./engine/src/content/browser/web_contents/web_contents_impl.cc:10012`
- `./engine/src/content/browser/web_contents/web_contents_impl.cc:10121`
- `./engine/src/content/public/browser/permission_controller_delegate.h:39`
- `./engine/src/content/browser/file_system_access/file_system_chooser.cc:412`
- `./engine/src/ui/shell_dialogs/select_file_dialog.cc:86`
- `./engine/src/ui/shell_dialogs/select_file_dialog_factory.h:31`
- `./engine/src/ui/shell_dialogs/select_file_dialog_mac.mm:164`
- `./engine/src/components/remote_cocoa/app_shim/select_file_dialog_bridge.mm:330`
- `./engine/src/content/public/browser/file_select_listener.h:28`
- `./engine/src/components/headless/clipboard/headless_clipboard.cc:43`
- `./engine/src/third_party/blink/common/page/page_zoom.cc:13`
- `./engine/src/third_party/blink/renderer/core/html/forms/html_input_element.cc:1847`
- `./engine/src/third_party/blink/renderer/core/html/forms/file_input_type.cc:63`
- `./engine/src/net/base/mime_util.cc:876`
- `./engine/src/third_party/blink/public/mojom/mediastream/media_stream.mojom:18`
- `./engine/src/content/browser/web_contents/web_contents_view_mac.mm:268`
- `./engine/src/content/browser/web_contents/web_drag_dest_mac.mm:345`

## 五、验收标准与执行命令

- `bun script/build.js`、`gn check //web0:web0_client`、`./test.sh` 通过，上述端到端用例全过。
- 特性关闭的构建另出一次：`clipboard`、`drag-drop`、`file-dialog` 关着时文件选择回「没有选中」（日志 `web0: file chooser off, …`），剪贴板走内存——先粘贴得到空，页面复制一段文字后再粘贴读回同一段，系统剪贴板的格式清单前后一致（只比类型，不读内容）——页面不崩，退出码 0。
