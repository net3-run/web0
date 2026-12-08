# 0611 账号、同步与策略残留剔除 patch/accountTrim.js

目标包: patch
目标文件: ./patch/accountTrim.js
前置依赖: 0201, 0401, 0607, 0610

## 一、闭环目标

客户端没有账号体系。Google API 客户端、GCM 推送通道、sync、signin、policy 与 optimization guide 整条链不进 `//content` 的构建闭包。

## 二、核心设计与规范要求

1. 依赖链，2026-12-08 用 `gn path` 实测，括号内是闭包里的目标文件数：
   - `//google_apis`（60，连带 gcm、gcm_driver、fcm 共 52）：`content/browser/BUILD.gn:252`。
   - sync（287）与 signin（64）：`content/browser/BUILD.gn:214` 的 WebAuthn 浏览器侧依赖它们，拉入行是 `components/webauthn/core/browser/BUILD.gn:20` 与 `:19`。
   - policy（122）：`services/network/BUILD.gn:444` 在 mac 上无条件链接企业平台认证；下载组件又经 Safe Browsing 的文件类型策略依赖它的浏览器侧。
   - optimization guide（205，连带 update_client 约 100）：`content/public/browser/BUILD.gn:637` 的语言检测模型服务。autofill 与密码管理的公共部分随它进来。
2. WebAuthn 的浏览器侧去掉对 sync 与 signin 的依赖：通行密钥的同步第一版不做，本地认证保留。与 0607 的 `webauthn` 特性改同一个文件，按登记顺序链式套用。
3. `safe_browsing_mode = 0` 与 `build_with_model_execution = false` 是声明的参数，被根构建图的 Chrome 目标锁住，后者由 `chrome/browser/ai/BUILD.gn:10` 断言。0201 的 `patch/rule/buildMount.js` 解锁之后先实测这两个参数各能摘多少，能摘的按 0401 的办法写进基线，摘不动的再打补丁。
4. Safe Browsing 设成 0 档之后，上游自己断开了下载组件到文件类型策略的链，判定条件在 `components/download/internal/common/BUILD.gn:94`。
5. 企业平台认证从网络服务摘掉之后，受管理的认证行为会变，`kerberos` 特性（0405）的用例要复测。
6. `//components/prefs` 与 `//components/keyed_service` 保留，客户端的配置与特性开关要用。
7. 语言检测模型服务被摘之后，Blink platform 对它的调用（`third_party/blink/renderer/platform/BUILD.gn:1905` 一带的依赖）与 0606 的 `built-in-ai` 补丁一起收口，两边只留一处空实现。

## 三、测试

- 闭包里 `google_apis`、`components/sync`、`components/signin`、`components/policy`、`components/optimization_guide`、`components/update_client` 的目标文件数都是 0。
- 回归：登录态 cookie、下载、WebAuthn 的本地认证、`kerberos` 各开与各关都正常。

## 四、相对参考路径

- `./engine/src/content/browser/BUILD.gn:214`
- `./engine/src/content/browser/BUILD.gn:252`
- `./engine/src/content/public/browser/BUILD.gn:637`
- `./engine/src/components/webauthn/core/browser/BUILD.gn:19`
- `./engine/src/components/webauthn/core/browser/BUILD.gn:20`
- `./engine/src/services/network/BUILD.gn:444`
- `./engine/src/components/download/internal/common/BUILD.gn:94`
- `./engine/src/components/safe_browsing/buildflags.gni:11`
- `./engine/src/components/optimization_guide/features.gni:51`
- `./engine/src/chrome/browser/ai/BUILD.gn:10`
- `./engine/src/third_party/blink/renderer/platform/BUILD.gn:1905`

## 五、验收标准与执行命令

- `bun patch.js --check` 通过，accountTrim 的规则处于同一状态。
- 闭包里上述六个目录为 0，体积差登记到 `issue/index.md` 第九节。
