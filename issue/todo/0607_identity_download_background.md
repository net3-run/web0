# 0607 WebAuthn、下载与后台任务 patch/blinkIdentity.js

目标包: patch
目标文件: ./patch/rule/blinkIdentity.js, ./patch/lib/ruleRegistry.js
前置依赖: 0201, 0603

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）；`device-bound-session` 的两条参数映射已在 A 层落地。

- 前提核对：五个模块与 content 段都在（`credentialmanagement`、`push_messaging`、`background_sync`、`background_fetch`、`preloading`；`content/browser` 的 webauth/download/push_messaging/background_sync/background_fetch/preloading 源与依赖）；`content/browser/BUILD.gn` 无条件挂 `//components/webauthn/core/browser`、`//components/download/*`、`//device/fido`。
- 前提核对：`enable_device_bound_sessions`（`net/features.gni`）与 `enable_bound_session_credentials`（`components/signin/features.gni`）都是 `declare_args`，桌面默认 true；`script/lib/featureTable.js` 已写两条。
- 已修：`./patch/blinkIdentity.js` → `./patch/rule/blinkIdentity.js`，补 registry 登记；写明两条参数分属 net 与 components/signin 两个 gni，不是同一文件。
- 结论：前提成立，路径已修。

## 一、闭环目标

`patch/rule/blinkIdentity.js` 拆五个此前无条件编入的 Tier B 特性：`webauthn`、`download`、`push`、`background-sync`、`prerender`。它们在 Blink 侧各是一个 `sub_modules` 条目，在 `content/browser` 侧各是一段 sources 加一条依赖，上游都没有开关。

## 二、核心设计与规范要求

1. 统一手法：`sub_modules` 过滤对应的 Blink 模块，IDL 清单同步删行；`content/browser/BUILD.gn` 里对应的 sources 段与依赖用 `wrapGuard` 包进 `web0_<特性>`；content 公开头仍引用的入口补最小空桩，约定与 0605 一致，模块被过滤的 DOM 入口不暴露，只裁后端的 API 保留并拒绝服务。
2. `webauthn`：过滤 `credentialmanagement` 模块，`navigator.credentials` 随之不暴露；收走 `content/browser/webauth` 与 `//components/webauthn/core/browser`、`//device/fido`。通行密钥登录已经普及，它进 `preset-standard`。
3. `download`：Blink 侧没有独立模块，`download` 属性在 core；裁 `content/browser/download` 与 `//components/download/database`、`//components/download/public/common`。客户端不提供下载处理时页面照常可用，它进 `preset-standard`。
4. `push` 与 `background-sync`：都建立在 Service Worker 上，特性表里两者都依赖 `service-worker`。收走 `content/browser/push_messaging`、`background_sync`、`background_fetch` 与三个模块。推送需要推送服务，后台同步会让 Service Worker 在后台联网，默认都不开。
5. `prerender`：收走 `content/browser/preloading`。页面里的 speculation rules 解析留在 core，裁掉后端后预加载不发生，省下的内存与后台请求在验收时量化。
6. 特性开关只翻 `args.gn`，补丁常驻；规则状态记 `engine/patch_state.json`。
7. `device-bound-session`（Device Bound Session Credentials）是 Tier A：`enable_device_bound_sessions`（声明在 `net/features.gni`）管网络侧，`enable_bound_session_credentials`（声明在 `components/signin/features.gni`）管浏览器侧，两个 `declare_args` 一起翻转，默认在桌面为 true。两条映射已落地（2026-12-08），经真实的 `gn gen` 与 `gn args --list` 核实；零补丁，本卡的补丁模块不处理它，归在这里只因为同属身份能力。

## 三、测试

- 关 `webauthn`：`navigator.credentials` 为 undefined，二进制无 `device/fido` 符号；开：通行密钥注册与断言各走通一次。
- 关 `download`：`<a download>` 与 `Content-Disposition: attachment` 不落盘，页面不崩；开：文件落到下载目录。
- 关 `push`、`background-sync`、`prerender`：对应 API 拒绝或静默，`ServiceWorker` 注册不受影响。
- 五特性的开关组合链接通过，`bun patch.js --check --root ./engine/src` 零漂移。
- `gnGen.test.js`：`device-bound-session` 关时两个参数为 false，开时为 true。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/modules/BUILD.gn`（`credentialmanagement`、`push_messaging`、`background_sync`、`background_fetch`）
- `./engine/src/content/browser/BUILD.gn`（`//components/webauthn/core/browser`、`//components/download/*`、`//device/fido`）
- `./engine/src/content/browser/webauth/authenticator_environment.cc`（webauth 后端入口）
- `./engine/src/content/browser/download/download_item_utils.cc`（download 后端入口）
- `./engine/src/content/browser/push_messaging/push_messaging_context.cc`（push 后端）
- `./engine/src/content/browser/background_sync/background_sync_context_impl.cc`（background-sync 后端）
- `./engine/src/content/browser/background_fetch/background_fetch_context.cc`（background-fetch 后端）
- `./engine/src/content/browser/preloading/`（prerender 后端目录）
- `./engine/src/net/features.gni`（`enable_device_bound_sessions`）
- `./engine/src/components/signin/features.gni`（`enable_bound_session_credentials`）

## 五、验收标准与执行命令

- 关 `webauthn`：`navigator.credentials` 为 undefined，`nm -m .../web0 | rg 'device::fido'` 为空；开：通行密钥注册与断言各走通一次。
- 关 `download`：`<a download>` 与 `Content-Disposition: attachment` 不落盘，页面不崩；开：文件落到下载目录。
- 关 `push`、`background-sync`、`prerender`：对应 API 拒绝或静默，`ServiceWorker` 注册不受影响；五特性的开关组合链接通过，`bun patch.js --check --root ./engine/src` 零漂移。
- `bun script/gnGen.js --features preset-minimal,device-bound-session --dry-run` 同时输出两条参数；`gnGen.test.js` 覆盖关/开两态。
