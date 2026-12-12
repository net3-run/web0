# 0606 非 declare_args 的上游开关接入：devtools、spellcheck 与 Skottie

目标包: patch
目标文件: ./patch/rule/upstreamFlag.js, ./patch/lib/ruleRegistry.js
前置依赖: 0201, 0401

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）。

- 前提核对：`enable_devtools_frontend = !is_ios && !is_fuchsia`（`content/browser/devtools/features.gni`）与 `enable_spellcheck = use_blink`（`components/spellcheck/spellcheck_build_features.gni`）都是普通赋值，不是 `declare_args`；`skia_support_skottie = !is_android && !is_castos`（`skia/features.gni`）；`content/utility/BUILD.gn` 无条件依赖 on_device_model 服务，Blink platform 无条件依赖语言检测。
- 已修：`enable_devtools_frontend` 的下游不止「前端资源 grit 包与 `devtools_frontend_host_impl` 两处」：还有 `content/public/common/BUILD.gn` 的 `ENABLE_DEVTOOLS_FRONTEND` buildflag（`content/browser/devtools/devtools_http_handler.cc` 读它）与 `content/browser/BUILD.gn` 的资源条件块；按符号列全，别漏 http handler。
- 已修：`skia_support_skottie` 的消费者只有 `//cc`（`cc/BUILD.gn` 两处），没有 `//ui`。
- 已修：`./patch/upstreamFlag.js` → `./patch/rule/upstreamFlag.js`，补 registry 登记。
- 结论：内容过期已修（前提成立）。

## 一、闭环目标

`patch/rule/upstreamFlag.js` 接管设不进 args.gn 的上游开关。`enable_devtools_frontend` 与 `enable_spellcheck` 是 .gni 里的普通赋值（不在 `declare_args`），161 也没有 `blink_enable_devtools` 这类替代参数；特性变量 `web0_devtools`、`web0_spellcheck` 落在 `embed/web0.gni`，特性开关只翻 `args.gn`。同一模块另有一个常关的 `skia_support_skottie`，它是界面动画库的开关，网页用不上，不接特性。

## 二、核心设计与规范要求

1. devtools：CDP 协议后端无条件编译——content/browser 的 public_deps 无条件含 devtools 的 protocol_sources，本卡不裁，留给开发者调试与自动化测试。裁剪面只有前端资源：`replace` 把 features.gni 的赋值改成 `enable_devtools_frontend = !is_ios && !is_fuchsia && web0_devtools`，文件头 `insertAfter` 加 web0.gni import。该变量的下游有三处：`content/browser/devtools/BUILD.gn` 的前端资源目标、`content/browser/BUILD.gn` 的资源条件块、`content/public/common/BUILD.gn` 的 `ENABLE_DEVTOOLS_FRONTEND` buildflag（`devtools_http_handler.cc` 读它）；关闭即不打包前端资源，`devtools://` 页面不可达。
2. devtools 运行期：http handler 由 `DevToolsAgentHost::StartRemoteDebuggingServer` 创建，客户端不传 `--remote-debugging-port` 就不启动，零补丁；开发者构建可以打开。
3. spellcheck：`replace` 把 `enable_spellcheck = use_blink` 改成 `enable_spellcheck = use_blink && web0_spellcheck`；下游的 `ENABLE_SPELLCHECK` buildflag 与 hunspell、browser/renderer 拼写目标随之编译期消失。
4. Skottie：`skia_support_skottie` 是 src 侧 `skia/features.gni` 的普通赋值，桌面为 true；它的消费者只有 `//cc`（`cc/BUILD.gn` 两处），网页内容不走它。`replace` 成 `skia_support_skottie = false`，常关，不设特性。
5. `built-in-ai` 的运行时（参数归 0405）：Blink platform 的 `public_deps` 里有 `//components/language_detection/core`，`content/utility` 的 `deps` 里有 `//services/on_device_model:on_device_model_service`，两处都是无条件依赖，LiteRT、xnnpack 与 libzip 由此进图。两条 `wrapGuard` 规则把它们包进 `web0_built_in_ai`；语言检测在 Blink platform 里对应的 `language_detection_model.cc` 一并包住，公开头保留入口、补最小空桩。
   - `webnn` 的服务侧同理（参数归 0405）：`content/browser/BUILD.gn` 无条件依赖 `//services/webnn:webnn_service`，它经 `services/webnn/BUILD.gn` 的 `if (build_tflite_with_xnnpack)` 带进 xnnpack，而 `build_tflite_with_xnnpack = false` 实测只少 8 个目标文件。同一模块再加规则，把服务对 TFLite 与 xnnpack 的依赖包进 `web0_webnn`。
   - `content/public/browser/BUILD.gn` 的语言检测模型服务带进 optimization guide 与 update_client 整条链，归 0611。
6. 规则状态三态记 `engine/patch_state.json`，源码不留注释。

## 三、测试

- `devtools` 关：devtools 前端资源不进 pak，`devtools://` 页面不可达；开：前端正常加载。
- `spellcheck` 关：hunspell 符号不进二进制，输入框无拼写红线；开：恢复。
- Skottie 关：二进制无 skottie 符号，CSS 动画与滚动渲染不受影响。

## 四、相对参考路径

- `./engine/src/content/browser/devtools/features.gni`（`enable_devtools_frontend` 的赋值）
- `./engine/src/content/browser/devtools/BUILD.gn`（`if (enable_devtools_frontend)` 的前端资源目标）
- `./engine/src/content/browser/BUILD.gn`（资源条件块与 devtools 协议源）
- `./engine/src/content/public/common/BUILD.gn`（`ENABLE_DEVTOOLS_FRONTEND` buildflag）
- `./engine/src/content/browser/devtools/devtools_http_handler.cc`（读 buildflag）
- `./engine/src/components/spellcheck/spellcheck_build_features.gni`（`enable_spellcheck` 的赋值）
- `./engine/src/components/spellcheck/BUILD.gn`（`ENABLE_SPELLCHECK` 的消费方）
- `./engine/src/skia/features.gni`（`skia_support_skottie`）
- `./engine/src/cc/BUILD.gn`（`if (skia_support_skottie)` 两处）
- `./engine/src/content/utility/BUILD.gn`（on_device_model 服务）
- `./engine/src/third_party/blink/renderer/platform/BUILD.gn`（语言检测依赖）

## 五、验收标准与执行命令

- 三个赋值翻转后 `gn gen` + `ninja` 编译通过；`bun patch.js --check --root ./engine/src` 零漂移。
- `devtools` 关：`gn desc engine/out/<build_key> //content/browser:browser deps --all | rg 'devtools_resources'` 为空，pak 里无 devtools 资源，`devtools://` 不可达；开：前端加载正常。
- `spellcheck` 关：`nm -m .../web0 | rg hunspell` 为空，输入框无拼写红线；`skia_support_skottie` 常关：`nm -m .../web0 | rg -i skottie` 为空，CSS 动画与滚动渲染不受影响。
