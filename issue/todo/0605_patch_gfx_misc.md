# 0605 WebGL/WebGPU 与系统能力裁剪 patch/blinkMisc.js

目标包: patch, embed
目标文件: ./patch/rule/blinkMisc.js, ./patch/lib/ruleRegistry.js, ./embed/BUILD.gn
前置依赖: 0503

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）。

- 前提核对：`webgl`/`webgpu` 在 `sub_modules`；`content/browser/BUILD.gn` 的 accessibility 源段（`render_accessibility_host`、`browser_accessibility_state_impl` 等）与 `//ui/accessibility` 依赖、geolocation/notification 后端源都在；`enable_screen_ai_service` 是 `services/screen_ai/buildflags/features.gni` 的 `declare_args`，桌面默认 true；`clipboard`/`drag-drop`/`file-dialog` 已是客户端 Core 特性（`embed/client/clipboard.cc` 等按 `BUILDFLAG(WEB0_*)` 编译）。
- 已修：`./patch/blinkMisc.js` → `./patch/rule/blinkMisc.js`，补 registry 登记；`./embed/BUILD.gn` 保留（clipboard/drag-drop 的编译开关在那里）。
- 已修：验收里「P06 全部特性在 macOS 完成组合编译」超出本卡范围（0601–0611 各自验证），改为本卡五特性，并写明与 0601/0604 共用的 `modules/BUILD.gn`、`content/browser/BUILD.gn` 不同段。
- 结论：前提成立，路径与验收范围已修。

## 一、闭环目标

`patch/rule/blinkMisc.js` 拆 `webgl`、`webgpu`、`accessibility`、`geolocation`、`notification` 五个 Tier B 特性；`clipboard`、`drag-drop`、`file-dialog` 由客户端实现（0204），不动上游，按特性编译。xslt 与 mathml 在 Blink core，归 0705。

## 二、核心设计与规范要求

1. `webgl` / `webgpu`：`sub_modules` 过滤两模块，IDL 清单同步；`modules/webgpu` 关闭时 Tint 与 Dawn wire 绑定不进链接图，Dawn 本体保留给 Skia Graphite（0503）。上游没有 `enable_webgpu` 类参数，`use_dawn` 只决定依赖形态。
2. `accessibility`：范围限定 content/browser 侧——accessibility 源文件段（`render_accessibility_host`、`browser_accessibility_state_impl` 及各平台 StateImpl/Manager 变体）与 `//ui/accessibility` 依赖收进 `web0_accessibility`；Blink core 的 AXObjectCache 与 modules/accessibility 保留，裁剪后的链接缺口补最小空桩。它同时带上一个 Tier A 参数：`enable_screen_ai_service` 是 `declare_args`，桌面默认 true，为 PDF 与图片的读屏提供 OCR，`accessibility` 关了就没有消费者，随特性一起翻转。
3. `geolocation` / `notification`：只裁 content/browser 后端（geolocation_service_impl、blink_notification_service_impl 与数据库实现），Blink API（core/geolocation、modules/notifications）保留；服务未注册时 mojo 调用走失败路径，权限查询返回不可用。notifications 模块对 service_worker 的引用由 0603 的规则处理。
4. `clipboard` / `drag-drop` / `file-dialog`：客户端在 `embed/client/` 里按 `web0_clipboard` 等条件编译系统实现（0204），上游零补丁。

## 三、测试

- 关 `webgpu`：Tint 符号不进二进制，`navigator.gpu` undefined；关 `webgl`：`getContext('webgl')` 返回 null。
- 关 `accessibility` / `geolocation` / `notification`：对应 DOM API 存在但拒绝服务，链接通过。
- `preset-standard` 开 clipboard、drag-drop、file-dialog 后桌面粘贴、拖放、文件选择完整。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/modules/BUILD.gn`（`webgl`、`webgpu` 条目）
- `./engine/src/third_party/blink/renderer/modules/webgpu/BUILD.gn`（Tint 与 Dawn wire）
- `./engine/src/content/browser/BUILD.gn`（accessibility 源段、`//ui/accessibility`、geolocation/notification 后端）
- `./engine/src/content/browser/accessibility/browser_accessibility_state_impl.cc`（平台 StateImpl/Manager 的入口）
- `./engine/src/content/browser/geolocation/geolocation_service_impl.cc`（geolocation 后端）
- `./engine/src/services/screen_ai/buildflags/features.gni`（`enable_screen_ai_service`）
- `./embed/client/clipboard.cc`、`./embed/client/file_dialog.cc`、`./embed/client/browser_client.cc`（客户端的 `BUILDFLAG(WEB0_CLIPBOARD|WEB0_DRAG_DROP|WEB0_FILE_DIALOG)`）

## 五、验收标准与执行命令

- 关 `webgpu`：Tint/Dawn wire 符号不进二进制，`navigator.gpu` undefined；关 `webgl`：`getContext('webgl')` 返回 null。
- 关 `accessibility`/`geolocation`/`notification`：对应 DOM API 存在但拒绝服务，链接通过；`gn desc ... //content/browser:browser deps --all | rg 'ui/accessibility|geolocation|notification'` 只余空桩入口。
- `preset-standard` 开 clipboard、drag-drop、file-dialog 后桌面粘贴、拖放、文件选择完整；`bun patch.js --check --root ./engine/src` 零漂移。
