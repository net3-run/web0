# 0609 崩溃上报可选化与 Chrome 专属服务剔除 patch/chromeLeftover.js

目标包: patch, embed
目标文件: ./patch/chromeLeftover.js, ./embed/BUILD.gn
前置依赖: 0201, 0401

## 一、闭环目标

把 `content/browser` 里两类与嵌入无关的东西分开处置：崩溃上报是客户端的选择，做成 Core 特性 `crash-reporter`，默认不链接；Payment Request、FedCM、WebSMS、数字证件与 optimization guide 挂钩依赖账号、支付或短信基础设施，客户端无从实现，永久剔除。

## 二、核心设计与规范要求

1. `crash-reporter` 是 Core 特性，零补丁。`//content` 的 browser、app、renderer 都不依赖 `//components/crash/core/app`，链接它的只有测试壳 `content/shell`；`//content/browser` 带的只是错误上报的接口。默认不链接，进程的崩溃处理回到系统默认行为；开启时 `embed/BUILD.gn` 按 `blink_wv_crash_reporter` 链接，上传地址与产品标识从 `client.json` 读。单进程里同时装两个崩溃处理器会互相抢异常端口，所以默认关。0401 第 6 条“剔除 crashpad 需要补丁”的前提由此更正。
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

- `./engine/src/content/shell/BUILD.gn:110`
- `./engine/src/components/crash/core/app/BUILD.gn`
- `./engine/src/content/browser/BUILD.gn:182`
- `./engine/src/content/browser/BUILD.gn:184`
- `./engine/src/content/browser/BUILD.gn:3480`
- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:133`
- `./engine/src/content/browser/payments/installed_payment_apps_finder_impl.cc`
- `./engine/src/content/browser/webid/accounts_fetcher.cc`
- `./engine/src/content/browser/digital_credentials/cross_device_request_dispatcher.cc`

## 五、验收标准与执行命令

- 默认构建链接通过且无 crashpad 与 payments 符号；`crash-reporter` 单独开启时编译通过；`bun patch.js --check --root ./engine/src` 零漂移。
