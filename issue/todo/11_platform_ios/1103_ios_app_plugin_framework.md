# 1103 App 打包与插件 framework

目标包: embed, script
目标文件: ./embed/platform/ios/BUILD.gn, ./embed/platform/ios/Info.plist, ./embed/platform/ios/entitlements.plist, ./script/iosFramework.js
前置依赖: 0404, 1102

## 一、闭环目标

组装 `ios_app_bundle("blink_client")`：客户端资源进 App 包，不带 `web-browser-engine` 授权也不带 JIT 授权；Rust 插件 cdylib 包成随包签名的 framework；真机与模拟器签名后可装可跑。

## 二、核心设计与规范要求

1. 目标形态：模板是 `build/config/ios/rules.gni:266` 的 `ios_app_bundle`（上游用例 `content/shell/BUILD.gn:685` 起）。不带上游单进程不需要的三个 `browserkit_extension`（`:736-750` 的 gpu/network/content 子包）与 `ios_app_ipa`（`:710`），后者只作分发参照；扩展模板 `content/shell/app/ios/extensions.gni:12` 是上游 BrowserEngineKit 多进程形态的对照，本产品单进程不用。
2. 授权：App 的 entitlements 只留必要项，不带 `com.apple.developer.web-browser-engine.*` 与 `com.apple.developer.cs.allow-jit`（上游扩展授权模板的这两项见 `content_process.appex.entitlements:7` 与 `:9`）；1101 已在真机验证无授权启动，本卡把它固化进打包产物。
3. 插件 framework：iOS 不支持把裸 `.dylib` 装进签名 App，必须是随包签名的 framework 壳。`script/iosFramework.js` 把 Rust cdylib（`aarch64-apple-ios` 与 `aarch64-apple-ios-sim` 两个目标）包成 `X.framework`（目录、Info.plist、头文件与二进制），嵌进 App 的 `Frameworks/` 并随 App 同签名；宿主经 `base::LoadNativeLibrary`（`native_library.h:73`，apple 实现走 dlopen，`native_library_apple.mm:33`）加载，按名取 `blink_plugin_main`。插件与 App 整包分发，不运行期下载。
4. 资源：pak、V8 快照、ICU、`client.json` 与应用网页目录放进 App 包，`client.json` 放包根（可执行文件同目录）。0404 的两种模式在包内的差异：zstd 内嵌模式下包内零外置资源文件；`ext-res` 模式下三者外置成包内只读文件直接 mmap。
5. 签名与 provisioning：开发期 `codesign` 加描述文件跑通真机；Ad Hoc、TestFlight、企业签等分发形态的取舍归 1203 的客户端发布打包，本卡只保证本地真机与模拟器可装可跑。

## 三、测试

- 真机与模拟器各安装启动一次，均无授权启动成功；插件 framework 加载并调通一个同步函数；包内资源清单断言（内嵌模式无外置 pak/snapshot/ICU 文件）。

## 四、相对参考路径

- `./engine/src/build/config/ios/rules.gni:266`
- `./engine/src/content/shell/BUILD.gn:685`
- `./engine/src/content/shell/BUILD.gn:710`
- `./engine/src/content/shell/BUILD.gn:736-750`
- `./engine/src/content/shell/app/ios/extensions.gni:12`
- `./engine/src/content/app/ios/appex/content_process.appex.entitlements:7`
- `./engine/src/content/app/ios/appex/content_process.appex.entitlements:9`
- `./engine/src/base/native_library.h:73`
- `./engine/src/base/native_library_apple.mm:33`
- `./engine/src/ios/web/content/BUILD.gn:9`
- `./script/iosFramework.js`

## 五、验收标准与执行命令

- `bun script/iosFramework.js <cdylib>` 产出 framework；`engine/src/third_party/ninja/ninja -C engine/out/<build_key> blink_webview:blink_client` 组包、签名、真机安装运行；两种资源模式各验一次。
