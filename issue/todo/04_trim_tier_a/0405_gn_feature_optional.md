# 0405 Tier A 可选能力的原生开关

目标包: script
目标文件: ./script/featureTable.js, ./script/gnGen.js, ./script/gnGen.test.js
前置依赖: 0105, 0401, 0402

## 一、闭环目标

把六个上游有 `declare_args`、此前要么被当成 Chrome 残留永久关掉、要么跟着上游默认编入的网页能力接入特性表：`mdns`、`net-reporting`、`kerberos`、`webxr`、`webnn`、`built-in-ai`。默认关闭，开启即编入。源码同步后实测（2026-12-08）：`mdns`、`net-reporting`、`kerberos`、`webxr` 零补丁成立；`webnn` 的参数关得掉三个后端，关不掉 WebNN 服务链入的 TFLite 与 xnnpack，补丁归 0606；`built-in-ai` 的参数关得掉开关，关不掉 LiteRT，补丁归 0606。

## 二、核心设计与规范要求

1. 特性到参数映射，参数名已对 `161.0.8207.0` 的 `gn args --list` 逐个核实：
   - `mdns` → `enable_mdns`，上游在五个目标平台默认 true；`net-reporting` → `enable_reporting`，上游默认 `use_blink`；`kerberos` → `use_kerberos`，桌面默认 true。三者都依赖 `net-http`。
   - `webxr` → `enable_vr`。`enable_openxr`、`enable_cardboard`、`enable_arcore` 只是它默认值的来源，不写。
   - `webnn` → `webnn_use_tflite`、`webnn_use_litert`、`webnn_use_chrome_ml_api` 一起翻转。三个都是 `declare_args`，上游在五个目标平台默认把 TFLite 与 LiteRT 后端打开，`services/webnn` 是 `//content/browser` 的无条件依赖；关 `webnn` 即三个后端全关。服务本体留在图里，它对 xnnpack 的依赖也不看这三个参数（`./engine/src/services/webnn/BUILD.gn:83` 只看 `build_tflite_with_xnnpack`），而 LiteRT 另有来路，见下一条。把 `build_tflite_with_xnnpack` 设成 false 实测只少 8 个目标文件，xnnpack 另有来路，摘掉它归 0606。
   - `built-in-ai` → `use_on_device_model_service`，上游在桌面与 iOS 默认 true。这个参数只管开关：`content/utility/BUILD.gn:62` 无条件依赖服务本体，Blink platform 又无条件依赖语言检测（`./engine/src/third_party/blink/renderer/platform/BUILD.gn:1864` → `//components/language_detection/core` → `//third_party/tflite`）。实测 `//blink_webview` 的构建闭包里有 LiteRT 349 个、xnnpack 1017 个目标文件，`build_tflite_with_xnnpack = false` 单独设了也摘不掉。这两处依赖要靠 `patch/upstreamFlag.js` 包进 `blink_wv_built_in_ai`，所以它是 Tier A 加 Tier B，负责卡并列 0606。
2. 这六项是网页能力，不是 Chrome 残留：Reporting API 与 NEL 由响应头驱动，mDNS 解析 `.local` 主机，Kerberos 是 Negotiate 认证。0401 的永久剔除清单因此删掉 `enable_reporting` 与 `enable_mdns`，改由本卡负责。
3. 平台约束沿用 0402 引入的列：`kerberos` 上游在 iOS 不编译，`webxr` 的默认值在 iOS 为 false，iOS 目标上生成器不写这两个参数。两者因此可以进预设。
4. `webnn` 与 `built-in-ai` 不进任何预设：开启各带一个机器学习运行时。
5. 两条相邻的结论留在本卡备查：`enable_media_remoting` 归 0401 永久关闭，它是投送到 Cast 接收端，客户端没有接收端；`enable_library_cdms` 在桌面上默认 true，关掉则 `./engine/src/media/cdm/library_cdm/cdm_paths.gni:8` 断言失败，EME 没有可用的 CDM，DRM 需要商业授权，不进规划。

## 三、测试

- `gnGen.test.js`：六个特性的参数行；关 `webnn` 时三个后端参数都是 false；iOS 目标不输出 `use_kerberos` 与 `enable_vr`；预设的快照随新成员更新。
- macOS 分别开启六项各编一版，`nm` 确认关 `webnn` 后三个后端符号消失（TFLite 与 xnnpack 要等 0606 的补丁）、关 `built-in-ai` 无模型服务符号；开 `kerberos` 后 Negotiate 质询得到响应，开 `mdns` 后 `.local` 主机可解析。

## 四、相对参考路径

- `./engine/src/net/features.gni:22`
- `./engine/src/net/features.gni:32`
- `./engine/src/net/features.gni:36`
- `./engine/src/device/vr/buildflags/buildflags.gni:51`
- `./engine/src/services/webnn/features.gni:12`
- `./engine/src/services/webnn/BUILD.gn:80`
- `./engine/src/services/on_device_model/on_device_model.gni:17`
- `./engine/src/content/utility/BUILD.gn:62`
- `./engine/src/third_party/blink/renderer/platform/BUILD.gn:1864`
- `./engine/src/services/webnn/BUILD.gn:83`
- `./engine/src/media/cdm/library_cdm/cdm_paths.gni:8`
- `./engine/src/content/browser/BUILD.gn:301`
- `./engine/src/content/browser/BUILD.gn:322`
- `./engine/src/media/media_options.gni:275`
- `./engine/src/media/media_options.gni:386`

## 五、验收标准与执行命令

- `bun test script/` 全绿；`bun script/gnGen.js --features preset-full,webnn,built-in-ai` 写出的 `args.gn` 经源码树自带的 `gn gen` 校验，无未声明参数。
