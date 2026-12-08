# 0606 非 declare_args 的上游开关接入：devtools、spellcheck 与 Skottie

目标包: patch
目标文件: ./patch/upstreamFlag.js
前置依赖: 0201, 0401

## 一、闭环目标

`patch/upstreamFlag.js` 接管设不进 args.gn 的上游开关。`enable_devtools_frontend` 与 `enable_spellcheck` 是 .gni 里的普通赋值（不在 `declare_args`），161 也没有 `blink_enable_devtools` 这类替代参数；特性变量 `blink_wv_devtools`、`blink_wv_spellcheck` 落在 `embed/blink_wv.gni`，特性开关只翻 `args.gn`。同一模块另有一个常关的 `skia_support_skottie`，它是界面动画库的开关，网页用不上，不接特性。

## 二、核心设计与规范要求

1. devtools：CDP 协议后端无条件编译——content/browser 的 public_deps 无条件含 devtools 的 protocol_sources，本卡不裁，留给开发者调试与自动化测试。裁剪面只有前端资源：`replace` 把 features.gni 的赋值改成 `enable_devtools_frontend = !is_ios && !is_fuchsia && blink_wv_devtools`，文件头 `insertAfter` 加 blink_wv.gni import。该变量的下游只有前端资源 grit 包与 `devtools_frontend_host_impl` 两处条件块，关闭即不打包前端资源。
2. devtools 运行期：http handler 由 `DevToolsAgentHost::StartRemoteDebuggingServer` 创建，客户端不传 `--remote-debugging-port` 就不启动，零补丁；开发者构建可以打开。
3. spellcheck：`replace` 把 `enable_spellcheck = use_blink` 改成 `enable_spellcheck = use_blink && blink_wv_spellcheck`；下游的 `ENABLE_SPELLCHECK` buildflag 与 hunspell、browser/renderer 拼写目标随之编译期消失。
4. Skottie：`skia_support_skottie` 是 src 侧 `skia/features.gni` 的普通赋值，桌面为 true；它的消费者只有 `//cc` 与 `//ui` 的封装，网页内容不走它。`replace` 成 `skia_support_skottie = false`，常关，不设特性。
5. `built-in-ai` 的运行时（参数归 0405）：Blink platform 的 `public_deps` 里有 `//components/language_detection/core`，`content/utility` 的 `deps` 里有 `//services/on_device_model:on_device_model_service`，两处都是无条件依赖，LiteRT、xnnpack 与 libzip 由此进图。两条 `wrapGuard` 规则把它们包进 `blink_wv_built_in_ai`；语言检测在 Blink platform 里对应的 `language_detection_model.cc` 一并包住，公开头保留入口、补最小空桩。
   - `webnn` 的服务侧同理（参数归 0405）：`./engine/src/content/browser/BUILD.gn:322` 无条件依赖 `//services/webnn:webnn_service`，它经 `./engine/src/services/webnn/BUILD.gn:83` 带进 xnnpack，而 `build_tflite_with_xnnpack = false` 实测只少 8 个目标文件。同一模块再加规则，把服务对 TFLite 与 xnnpack 的依赖包进 `blink_wv_webnn`。
   - `./engine/src/content/public/browser/BUILD.gn:637` 的语言检测模型服务带进 optimization guide 与 update_client 整条链，归 0611。
6. 规则状态三态记 `engine/patch_state.json`，源码不留注释。

## 三、测试

- `devtools` 关：devtools 前端资源不进 pak，`devtools://` 页面不可达；开：前端正常加载。
- `spellcheck` 关：hunspell 符号不进二进制，输入框无拼写红线；开：恢复。
- Skottie 关：二进制无 skottie 符号，CSS 动画与滚动渲染不受影响。

## 四、相对参考路径

- `./engine/src/content/browser/devtools/features.gni:8`
- `./engine/src/content/browser/devtools/BUILD.gn:15`
- `./engine/src/content/browser/BUILD.gn:403`
- `./engine/src/content/browser/BUILD.gn:3501`
- `./engine/src/content/browser/devtools/devtools_agent_host_impl.cc:215`
- `./engine/src/components/spellcheck/spellcheck_build_features.gni:8`
- `./engine/src/components/spellcheck/BUILD.gn:11`
- `./engine/src/skia/features.gni:34`
- `./engine/src/cc/BUILD.gn:1058`

## 五、验收标准与执行命令

- 三个赋值翻转后 gn gen + ninja 编译通过；`bun patch.js --check --root ./engine/src` 零漂移。
