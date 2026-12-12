# 0611 账号、同步与策略残留剔除 patch/accountTrim.js

目标包: patch
目标文件: ./patch/rule/accountTrim.js, ./patch/lib/ruleRegistry.js
前置依赖: 0201, 0401, 0607, 0610

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）。

- 前提核对：`gn path <out> //web0:web0_core <target>` 实测：google_apis、components/sync、components/ukm、components/optimization_guide/core 的路径都经过 `//content/browser`；policy 的路径是 `//web0:web0_core → //services/network:network_service → //components/enterprise/platform_auth → //components/policy/core/common`。
- 已修：卡面「policy（122）：`services/network/BUILD.gn` 在 mac 上无条件链接企业平台认证」的目标名要写成 `//components/enterprise/platform_auth`（它再拉 policy），不是 `//components/policy`；行号删掉。
- 已修：第 3 条「等 0201 的 `patch/rule/buildMount.js` 解锁之后先实测」不成立：`buildMount.js` 只清根分组，不解断言（`issue/index.md` 第八节第 30 条、0401 第 4 条）。`safe_browsing_mode = 0` 与 `build_with_model_execution = false` 要在断言处打补丁，归本卡。
- 已修：`./patch/accountTrim.js` → `./patch/rule/accountTrim.js`，补 registry 登记。
- 结论：内容过期已修（依赖前提成立）。

## 一、闭环目标

客户端没有账号体系。Google API 客户端、GCM 推送通道、sync、signin、policy 与 optimization guide 整条链不进 `//content` 的构建闭包。

## 二、核心设计与规范要求

1. 依赖链，2026-12-08 用 `gn path` 实测，括号内是闭包里的目标文件数：
   - `//google_apis`（60，连带 gcm、gcm_driver、fcm 共 52）：`content/browser/BUILD.gn` 的无条件依赖。
   - sync（287）与 signin（64）：`content/browser/BUILD.gn` 的 WebAuthn 浏览器侧依赖它们，拉入行是 `components/webauthn/core/browser/BUILD.gn` 的 `//components/signin/public/base`、`//components/signin/public/identity_manager` 与 `//components/sync`。
   - policy（122）：`services/network/BUILD.gn` 在 mac 上无条件挂 `//components/enterprise/platform_auth`，它再拉 `//components/policy/core/common`；下载组件又经 Safe Browsing 的文件类型策略依赖它的浏览器侧。
   - optimization guide（205，连带 update_client 约 100）：`content/public/browser/BUILD.gn` 的语言检测模型服务。autofill 与密码管理的公共部分随它进来。
2. WebAuthn 的浏览器侧去掉对 sync 与 signin 的依赖：通行密钥的同步第一版不做，本地认证保留。与 0607 的 `webauthn` 特性改同一个文件，按登记顺序链式套用。
3. `safe_browsing_mode = 0` 与 `build_with_model_execution = false` 是声明的参数，被根构建图的 Chrome 目标锁住，后者由 `chrome/browser/ai/BUILD.gn` 的 `assert(build_with_model_execution)` 拦下；`buildMount.js` 不解锁它们（0401 第 4 条），要在断言处打补丁再实测各能摘多少。
4. Safe Browsing 设成 0 档之后，上游自己断开了下载组件到文件类型策略的链，判定条件在 `components/download/internal/common/BUILD.gn:94`。
5. 企业平台认证从网络服务摘掉之后，受管理的认证行为会变，`kerberos` 特性（0405）的用例要复测。
6. `//components/prefs` 与 `//components/keyed_service` 保留，客户端的配置与特性开关要用。
7. 语言检测模型服务被摘之后，Blink platform 对它的调用（`third_party/blink/renderer/platform/BUILD.gn` 的 `//components/language_detection/core` 与 `language_detection/language_detection_model.cc`）与 0606 的 `built-in-ai` 补丁一起收口，两边只留一处空实现。

## 三、测试

- 闭包里 `google_apis`、`components/sync`、`components/signin`、`components/policy`、`components/optimization_guide`、`components/update_client` 的目标文件数都是 0。
- 回归：登录态 cookie、下载、WebAuthn 的本地认证各开与各关都正常；`kerberos` 的开与关要复测（企业平台认证被摘后受管理认证的行为会变）。

## 四、相对参考路径

- `./engine/src/content/browser/BUILD.gn`（`//google_apis`、`//components/webauthn/core/browser`）
- `./engine/src/content/public/browser/BUILD.gn`（语言检测模型服务）
- `./engine/src/components/webauthn/core/browser/BUILD.gn`（`//components/signin/public/*`、`//components/sync`）
- `./engine/src/services/network/BUILD.gn`（mac 上的 `//components/enterprise/platform_auth`）
- `./engine/src/components/download/internal/common/BUILD.gn`（Safe Browsing 的判定条件）
- `./engine/src/components/safe_browsing/buildflags.gni`（`safe_browsing_mode`）
- `./engine/src/components/optimization_guide/features.gni`（optimization guide 的开关）
- `./engine/src/chrome/browser/ai/BUILD.gn`（`assert(build_with_model_execution)`）
- `./engine/src/third_party/blink/renderer/platform/BUILD.gn`（语言检测与 `//components/language_detection/core`）

## 五、验收标准与执行命令

- `bun patch.js --check` 通过，`accountTrim` 的规则处于同一状态。
- `gn desc engine/out/<build_key> //web0:web0_core deps --all | rg '^//google_apis|^//components/(sync|signin|policy|optimization_guide|update_client)'` 为空。
- 体积差记入 `issue/baseline_mac.md` 的体积归因（不改 `issue/index.md` 的计划表）。
