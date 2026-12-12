# 0609 崩溃上报可选化与 Chrome 专属服务剔除 patch/chromeLeftover.js

目标包: patch, embed
目标文件: ./patch/rule/chromeLeftover.js, ./patch/lib/ruleRegistry.js, ./embed/BUILD.gn
前置依赖: 0201, 0401

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）。

- 前提核对：`//components/crash/core/app` 只被 `content/shell/BUILD.gn` 链接，`//content` 的 browser/app/renderer 不依赖它；`content/browser/BUILD.gn` 有 `//components/payments/*`、`//components/optimization_guide/*`、`webid/`、`sms/`、`digital_credentials/` 的源；`crash-reporter` 是 TIER_CORE，已进 `embed/web0.gni`。
- 已修：`./patch/chromeLeftover.js` → `./patch/rule/chromeLeftover.js`，补 registry 登记；原文引「0401 第 6 条」有误，crashpad 无需补丁写在 0401 第 8 条。
- 已修：`gn gen` 通过不等于剔除生效，验收补 `gn desc` 的 payments/optimization_guide/sms 目标数为 0。
- 结论：前提成立，路径与交叉引用已修。

## 一、闭环目标

把 `content/browser` 里两类与嵌入无关的东西分开处置：崩溃上报是客户端的选择，做成 Core 特性 `crash-reporter`，默认不链接；Payment Request、FedCM、WebSMS、数字证件与 optimization guide 挂钩依赖账号、支付或短信基础设施，客户端无从实现，永久剔除。

## 二、核心设计与规范要求

1. `crash-reporter` 是 Core 特性，零补丁。`//content` 的 browser、app、renderer 都不依赖 `//components/crash/core/app`，链接它的只有测试壳 `content/shell`；`//content/browser` 带的只是错误上报的接口。默认不链接，进程的崩溃处理回到系统默认行为；开启时 `embed/BUILD.gn` 按 `web0_crash_reporter` 链接，产品标识与上传地址是构建期常量（入口即配置，崩溃上报不是应用级行为，不从命令行或主脚本读）。单进程里同时装两个崩溃处理器会互相抢异常端口，所以默认关。0401 第 8 条已确认 crashpad 无需补丁剔除。
2. 永久剔除、不设特性，API 缺失时网页自行回退到普通流程：
   - Payment Request：`payments` 模块、`content/browser/payments` 与 `//components/payments/mojom`、`//components/payments/content/icon`。
   - FedCM：`content/browser/webid`，它需要浏览器掌握身份提供方的账号。
   - WebSMS：`content/browser/sms`，依赖 Android 的短信检索服务。
   - 数字证件：`content/browser/digital_credentials`。
3. optimization guide：`//components/optimization_guide/core` 是 `//content/browser` 的无条件依赖，那是 Chrome 的机器学习提示服务，嵌入构建里没有提供方，一并收走。
4. 手法：`content/browser/BUILD.gn` 里对应的 sources 段与依赖用 `wrapGuard` 包进一个常关的基线参数，`payments` 模块从 `sub_modules` 过滤，public 头仍引用的入口补最小空桩。
5. 不在本卡：`//components/ukm`、`//components/metrics` 与 `//components/variations` 被 net、Blink、viz 深度引用，剔除属 Tier C，结论记在 index 第九节。

## 三、测试

- 关 `crash-reporter`：二进制无 crashpad 符号，人为触发崩溃时由系统默认处理器接管；开：转储写到配置的目录。
- 永久剔除后：`window.PaymentRequest` 为 undefined，`navigator.credentials.get` 带 `identity` 选项时按不支持拒绝，登录页回落到弹窗流程；`gn gen` 与链接通过。
- `bun patch.js --check --root ./engine/src` 零漂移。

## 四、相对参考路径

- `./engine/src/content/shell/BUILD.gn`（`//components/crash/core/app` 的唯一消费方）
- `./engine/src/components/crash/core/app/BUILD.gn`（`crashpad_handler`）
- `./engine/src/content/browser/BUILD.gn`（`//components/payments/*`、`//components/optimization_guide/*`、`webid/`、`sms/`、`digital_credentials/`）
- `./engine/src/third_party/blink/renderer/modules/BUILD.gn`（`payments` 条目）
- `./engine/src/content/browser/payments/installed_payment_apps_finder_impl.cc`（payments 入口）
- `./engine/src/content/browser/webid/accounts_fetcher.cc`（FedCM 入口）
- `./engine/src/content/browser/sms/sms_fetcher_impl.cc`（WebSMS 入口）
- `./engine/src/content/browser/digital_credentials/cross_device_request_dispatcher.cc`（数字证件入口）

## 五、验收标准与执行命令

- 默认构建链接通过且 `nm -m .../web0 | rg -i 'crashpad|payments'` 为空；`crash-reporter` 单独开启时编译通过，转储写到配置目录。
- `gn desc engine/out/<build_key> //content/browser:browser deps --all | rg 'payments|optimization_guide|webid|sms|digital_credentials'` 只剩空桩入口。
- `window.PaymentRequest` 为 undefined，`navigator.credentials.get` 带 `identity` 选项时按不支持拒绝；`bun patch.js --check --root ./engine/src` 零漂移。
