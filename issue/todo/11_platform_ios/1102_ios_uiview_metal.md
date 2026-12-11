# 1102 iOS UIView 与 Metal 宿主

目标包: embed
目标文件: ./embed/platform/ios/client_shell.h, ./embed/platform/ios/client_shell.mm
前置依赖: 1101

## 一、闭环目标

客户端自己的 `UIViewController` 与窗口承载 `//content` 的 iOS 视图，Metal 上屏，触控、软键盘与前后台生命周期跑通；事件循环就是 UIKit 主循环，不换泵。

## 二、核心设计与规范要求

1. 范围与挂载：仅 `use_blink = true` 构建可用（`use_blink` 关闭时被 `ios_assert_no_deps` 拦截）。content 的 iOS 视图源文件在 `content/browser/BUILD.gn:2814` 的 `is_ios` 分支无条件编入，iphoneos 分支（`:2836-2855`）的取舍按 1101 的补丁结论。客户端不接收外部窗口句柄：外壳自建 `UIWindow` 与 `UIViewController`，把 `RenderWidgetHostViewIOS` 的 `RenderWidgetUIView`（创建点 `render_widget_host_view_ios.mm:107`）加进自己的视图层级；uiview 变体默认宽高自适应（`render_widget_host_view_ios_uiview.mm:135` 的 `autoresizingMask`），再设 `contentScaleFactor`。
2. 事件循环：iOS 的 UI 泵是 `MessagePumpCFRunLoop`（`message_pump.cc:205-210`，注释原话是 native runloop 必需），跑在调用 `ContentMain` 的线程，即 UIKit 主线程；0202 已定客户端拥有消息循环、不换泵。startup tasks 在 iOS 与 Android 一样异步推进（`browser_main_loop.cc:1008` 的 `IS_ANDROID||IS_IOS` 分支与 `:1021`），引擎 ready 语义沿用 1002 的二选一结论。
3. 输入：文本输入走 1101 摘钩子后的 `UIView<UITextInput>` 路径，软键盘、中文输入法与选区手柄沿用 1101 的真机结论；多点触控经 RWHV 的手势链；`UIApplicationDidEnterBackgroundNotification` 时压内存并停合成，回前台恢复。
4. 上屏：Graphite + Dawn Metal（0503），CAMetalLayer 承载；外接屏幕与缩放变化只验证不清退。
5. 应用的入口是启动脚本（1601、1604）：清单 `start` 是 `.js` 时主脚本线程跑它，脚本调 `allow` 声明权限、调 `load(url)` 决定唯一的视图加载什么；`start` 是页面时直接加载它。移动端没有 `web0:window`，没有多窗口、移动、置顶与穿透，能力表里这些全为假。只有 `UIViewController` 里那一个视图，`load` 只是导航同一个 `WebContents`。

## 三、测试

- 真机与模拟器各一遍：网页加载、惯性滚动帧率、软键盘中文输入、前后台切换不崩溃。
- `start: "main.js"` 时脚本调 `load('app://localhost/index.html')` 后视图显示该页；`web0:window` 为 `undefined`。

## 四、相对参考路径

- `./engine/src/content/browser/BUILD.gn:2814`
- `./engine/src/content/browser/BUILD.gn:2836`
- `./engine/src/content/browser/BUILD.gn:2855`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios.mm:107`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.mm:135`
- `./engine/src/base/message_loop/message_pump.cc:205-210`
- `./engine/src/content/browser/browser_main_loop.cc:1008`
- `./engine/src/content/browser/browser_main_loop.cc:1021`

## 五、验收标准与执行命令

- 真机与模拟器渲染、输入、生命周期测试全绿；`bun patch.js --check` 通过，产物在 `engine/out/<build_key>`。
