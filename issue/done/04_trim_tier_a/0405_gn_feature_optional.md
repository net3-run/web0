# 0405 Tier A 可选能力的原生开关

目标包: script
目标文件: ./script/lib/featureTable.js, ./script/gnGen.test.js
前置依赖: 0105, 0401, 0402

### 甄别记录

2026-12-12 甄别。分类 A（本机可做）：六项映射已落地，剩余是注释、快照与闭包断言；`gn args --list`、`gn desc` 可验。

- 前提核对：`enable_mdns`/`enable_reporting`/`use_kerberos`（`net/features.gni`）、`enable_vr`（`device/vr/buildflags/buildflags.gni`）、`webnn_use_tflite`/`webnn_use_litert`/`webnn_use_chrome_ml_api`（`services/webnn/features.gni`）、`use_on_device_model_service`（`services/on_device_model/on_device_model.gni`）都在，默认值如卡所述；`script/lib/featureTable.js` 已写入六项，`kerberos`/`webxr` 带 `no_os_li: ['ios']`。
- 前提核对：`services/webnn/BUILD.gn` 的 xnnpack 依赖只看 `build_tflite_with_xnnpack`，`content/utility/BUILD.gn` 无条件依赖 `//services/on_device_model:on_device_model_service`，Blink platform 无条件依赖 `//components/language_detection/core`——两条补丁仍归 0606。
- 已修：`./script/gnGen.js` 从目标文件里删掉（平台列由特性表与 `gnArg.js` 处理，生成器不用改）。
- 已修：kerberos 的 Negotiate 与 mDNS 的 `.local` 验证要外部 KDC 与局域网设备，标为可选环境项，不作验收门槛。
- 结论：保留（前提成立，验收收敛到 args 与闭包）。

## 一、闭环目标

把六个上游有 `declare_args`、此前要么被当成 Chrome 残留永久关掉、要么跟着上游默认编入的网页能力接入特性表：`mdns`、`net-reporting`、`kerberos`、`webxr`、`webnn`、`built-in-ai`。默认关闭，开启即编入。源码同步后实测（2026-12-08）：`mdns`、`net-reporting`、`kerberos`、`webxr` 零补丁成立；`webnn` 的参数关得掉三个后端，关不掉 WebNN 服务链入的 TFLite 与 xnnpack，补丁归 0606；`built-in-ai` 的参数关得掉开关，关不掉 LiteRT，补丁归 0606。

## 二、核心设计与规范要求

1. 特性到参数映射，参数名已对 `161.0.8207.0` 的 `gn args --list` 逐个核实：
   - `mdns` → `enable_mdns`，上游在五个目标平台默认 true；`net-reporting` → `enable_reporting`，上游默认 `use_blink`；`kerberos` → `use_kerberos`，桌面默认 true。三者都依赖 `net-http`。
   - `webxr` → `enable_vr`。`enable_openxr`、`enable_cardboard`、`enable_arcore` 只是它默认值的来源，不写。
   - `webnn` → `webnn_use_tflite`、`webnn_use_litert`、`webnn_use_chrome_ml_api` 一起翻转。三个都是 `declare_args`，上游在五个目标平台默认把 TFLite 与 LiteRT 后端打开，`services/webnn` 是 `//content/browser` 的无条件依赖；关 `webnn` 即三个后端全关。服务本体留在图里，它对 xnnpack 的依赖也不看这三个参数（`services/webnn/BUILD.gn` 的 `if (build_tflite_with_xnnpack)` 只看那一个），而 LiteRT 另有来路，见下一条。把 `build_tflite_with_xnnpack` 设成 false 实测只少 8 个目标文件，xnnpack 另有来路，摘掉它归 0606。
   - `built-in-ai` → `use_on_device_model_service`，上游在桌面与 iOS 默认 true。这个参数只管开关：`content/utility/BUILD.gn` 无条件依赖服务本体，Blink platform 又无条件依赖语言检测（`third_party/blink/renderer/platform/BUILD.gn` 的 `//components/language_detection/core` → `//third_party/tflite`）。实测 `//web0` 的构建闭包里有 LiteRT 349 个、xnnpack 1017 个目标文件，`build_tflite_with_xnnpack = false` 单独设了也摘不掉。这两处依赖要靠 `patch/rule/upstreamFlag.js` 包进 `web0_built_in_ai`，所以它是 Tier A 加 Tier B，负责卡并列 0606。
2. 这六项是网页能力，不是 Chrome 残留：Reporting API 与 NEL 由响应头驱动，mDNS 解析 `.local` 主机，Kerberos 是 Negotiate 认证。0401 的永久剔除清单因此删掉 `enable_reporting` 与 `enable_mdns`，改由本卡负责。
3. 平台约束沿用 0402 引入的列：`kerberos` 上游在 iOS 不编译，`webxr` 的默认值在 iOS 为 false，iOS 目标上生成器不写这两个参数。两者因此可以进预设。
4. `webnn` 与 `built-in-ai` 不进任何预设：开启各带一个机器学习运行时。
5. 两条相邻的结论留在本卡备查：`enable_media_remoting` 归 0401 永久关闭，它是投送到 Cast 接收端，客户端没有接收端；`enable_library_cdms` 在桌面上默认 true，关掉则 `media/cdm/library_cdm/cdm_paths.gni` 的断言失败，EME 没有可用的 CDM，DRM 需要商业授权，不进规划。

## 三、测试

- `gnGen.test.js`：六个特性的参数行；关 `webnn` 时三个后端参数都是 false；iOS 目标不输出 `use_kerberos` 与 `enable_vr`；预设的快照随新成员更新。
- 六项各编一版的符号检查与行为（Negotiate、`.local`、模型服务）要实编与外部环境，归 1202 的基准与可选的抽测；本卡验收只看 `args.gn` 与 `gn desc` 的闭包。

## 四、相对参考路径

- `./engine/src/net/features.gni`（`enable_mdns`、`enable_reporting`、`use_kerberos`）
- `./engine/src/net/BUILD.gn`（`enable_mdns`、`enable_reporting` 的条件块）
- `./engine/src/device/vr/buildflags/buildflags.gni`（`enable_vr` 的推导）
- `./engine/src/services/webnn/features.gni`（三个 WebNN 后端参数）
- `./engine/src/services/webnn/BUILD.gn`（`if (build_tflite_with_xnnpack)` 与 LiteRT）
- `./engine/src/services/on_device_model/on_device_model.gni`（`use_on_device_model_service`）
- `./engine/src/content/utility/BUILD.gn`（无条件依赖 on_device_model 服务）
- `./engine/src/third_party/blink/renderer/platform/BUILD.gn`（无条件依赖 `//components/language_detection/core`）
- `./engine/src/media/cdm/library_cdm/cdm_paths.gni`（`enable_library_cdms` 的断言）
- `./engine/src/content/browser/BUILD.gn`（`//services/webnn:webnn_service` 无条件依赖）
- `./engine/src/media/media_options.gni`（`enable_media_remoting` 的声明）

## 五、验收标准与执行命令

- `./test.sh` 全绿；`bun script/gnGen.js --features preset-full,webnn,built-in-ai` 的 `args.gn` 经源码树自带 `gn gen` 校验，无未声明参数。
- `bun script/gnGen.js --features preset-standard,mdns,net-reporting,kerberos,webxr --dry-run` 的输出含六个参数的开启值；`x86_64-apple-ios` 目标的两行 `use_kerberos`/`enable_vr` 不出现（`no_os_li`）。
- `gn desc engine/out/<build_key> //web0:web0_core deps --all | rg '^//services/webnn'` 在关 `webnn` 时仍有服务（`services/webnn` 是 content/browser 的无条件依赖），但 `//third_party/xnnpack` 与 `//third_party/litert` 的目标数不随三个后端参数消失——这条差异是 0606 的补丁范围。
- `kerberos` 的 Negotiate 与 `mdns` 的 `.local` 只在有 KDC 与局域网设备时抽测，不作门槛。
