# 0605 WebGL/WebGPU 与系统能力裁剪 patch/blinkMisc.js

目标包: patch, embed
目标文件: ./patch/blinkMisc.js, ./embed/BUILD.gn
前置依赖: 0503

## 一、闭环目标

`patch/blinkMisc.js` 拆 `webgl`、`webgpu`、`accessibility`、`geolocation`、`notification` 五个 Tier B 特性；`clipboard`、`drag-drop`、`file-dialog` 由客户端实现（0204），不动上游，按特性编译。xslt 与 mathml 在 Blink core，归 0705。

## 二、核心设计与规范要求

1. `webgl` / `webgpu`：`sub_modules` 过滤两模块，IDL 清单同步；`modules/webgpu` 关闭时 Tint 与 Dawn wire 绑定不进链接图，Dawn 本体保留给 Skia Graphite（0503）。上游没有 `enable_webgpu` 类参数，`use_dawn` 只决定依赖形态。
2. `accessibility`：范围限定 content/browser 侧——accessibility 源文件段（`render_accessibility_host`、`browser_accessibility_state_impl` 及各平台 StateImpl/Manager 变体）与 `//ui/accessibility` 依赖收进 `blink_wv_accessibility`；Blink core 的 AXObjectCache 与 modules/accessibility 保留，裁剪后的链接缺口补最小空桩。它同时带上一个 Tier A 参数：`enable_screen_ai_service` 是 `declare_args`，桌面默认 true，为 PDF 与图片的读屏提供 OCR，`accessibility` 关了就没有消费者，随特性一起翻转。
3. `geolocation` / `notification`：只裁 content/browser 后端（geolocation_service_impl、blink_notification_service_impl 与数据库实现），Blink API（core/geolocation、modules/notifications）保留；服务未注册时 mojo 调用走失败路径，权限查询返回不可用。notifications 模块对 service_worker 的引用由 0603 的规则处理。
4. `clipboard` / `drag-drop` / `file-dialog`：客户端在 `embed/client/` 里按 `blink_wv_clipboard` 等条件编译系统实现（0204），上游零补丁。

## 三、测试

- 关 `webgpu`：Tint 符号不进二进制，`navigator.gpu` undefined；关 `webgl`：`getContext('webgl')` 返回 null。
- 关 `accessibility` / `geolocation` / `notification`：对应 DOM API 存在但拒绝服务，链接通过。
- `preset-standard` 开 clipboard、drag-drop、file-dialog 后桌面粘贴、拖放、文件选择完整。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:161`
- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:162`
- `./engine/src/third_party/blink/renderer/modules/webgpu/BUILD.gn:121`
- `./engine/src/content/browser/BUILD.gn:353`
- `./engine/src/content/browser/BUILD.gn:482`
- `./engine/src/content/browser/BUILD.gn:1081`
- `./engine/src/content/browser/BUILD.gn:1371`
- `./engine/src/content/browser/BUILD.gn:305`
- `./engine/src/services/screen_ai/buildflags/features.gni:9`

## 五、验收标准与执行命令

- P06 全部特性在 macOS 完成组合编译与功能验证；`bun patch.js --check --root ./engine/src` 零漂移。
