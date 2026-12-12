# 1103 App 打包与插件 framework

目标包: embed, script
目标文件: ./embed/platform/ios/BUILD.gn, ./embed/platform/ios/Info.plist, ./embed/platform/ios/entitlements.plist, ./script/iosFramework.js, ./script/iosFramework.test.js
前置依赖: 0404, 1102

## 一、闭环目标

组装 `ios_app_bundle("web0")`：客户端资源进 App 包，不带 `web-browser-engine` 授权也不带 JIT 授权；Rust 插件 cdylib 包成随包签名的 framework；真机与模拟器签名后可装可跑。

## 二、核心设计与规范要求

1. 目标形态：模板是 `build/config/ios/rules.gni:266` 的 `ios_app_bundle`（上游用例 `content/shell/BUILD.gn:685`）。不带上游单进程不需要的三个 `browserkit_extension`（`:736-750` 的 gpu/network/content 子包）与 `ios_app_ipa`（`:710`），后者只作分发参照；扩展模板 `content/shell/app/ios/extensions.gni:12` 是上游 BrowserEngineKit 多进程形态的对照，本产品单进程不用。
2. 授权：App 的 entitlements 只留必要项，不带 `com.apple.developer.web-browser-engine.*` 与 `com.apple.developer.cs.allow-jit`（上游扩展授权模板的这两项见 `content/app/ios/appex/content_process.appex.entitlements:7` 与 `:9`）；1101 已在真机验证无授权启动，本卡把它固化进打包产物。
3. 插件 framework：iOS 不支持把裸 `.dylib` 装进签名 App，必须是随包签名的 framework 壳。`script/iosFramework.js` 把 Rust cdylib（`aarch64-apple-ios` 与 `aarch64-apple-ios-sim` 两个目标）包成 `<模块名>.framework`（目录、`Info.plist`、`Modules/module.modulemap`、二进制 `<模块名>`），嵌进 App 的 `Frameworks/` 并随 App 同签名。宿主的查找路径是 `<exe 目录>/plugin/<模块名>/<模块名>.framework/<模块名>`（`embed/plugin/plugin_host.cc:436` 的 iOS 分支，框架名就是模块名，没有 `web0_` 前缀），按名取 `web0_plugin_main`。插件与 App 整包分发，不运行期下载。
4. 脚本形态：`script/iosFramework.js` 是 Bun 入口（`script/lib/` 之外的入口带 shebang 与 100755），只做四件事——建目录、写 `Info.plist`（`CFBundleIdentifier`、`CFBundleExecutable`、`CFBundlePackageType=FMWK`、`MinimumOSVersion`）、写 modulemap、拷二进制；同名的 `script/iosFramework.test.js` 用一个宿主的 `.dylib` 当输入，断言目录结构与 plist 字段，不依赖 iOS SDK，属于本卡可本机验证的 A 段。
5. GN 侧：`embed/platform/ios/BUILD.gn` 的 `ios_app_bundle("web0")` 用 `bundle_deps` 收 `:pak`、`:web0_resources` 与 `script/iosFramework.js` 产出的 framework 目录（`bundle_data` 的 `outputs` 落 `{{bundle_contents_dir}}/Frameworks/<模块名>.framework`）；`info_plist` 指向 `platform/ios/Info.plist`，`entitlements_path` 指向 `platform/ios/entitlements.plist`。
6. 资源：pak、V8 快照、ICU 与应用网页目录放在 App 包根目录，入口是网页目录里的 `main.js`。`PakPath()` 的 Apple 分支在 App 包里可用（`embed/client/content_main_delegate.cc:41-51` 走 `PathForFrameworkBundleResource`，没有 framework 时落到 `NSBundle.mainBundle`）。0404 的两种模式在包内的差异：zstd 内嵌模式下包内零外置资源文件；`ext-res` 模式下三者外置成包内只读文件直接 mmap。
7. 签名与 provisioning：开发期 `codesign` 加描述文件跑通真机；Ad Hoc、TestFlight、企业签等分发形态的取舍归 1203 的客户端发布打包，本卡只保证本地真机与模拟器可装可跑（真签名要开发者账号，属 D 段）。

## 三、测试

- 本机（A 段）：`bun test script/iosFramework.test.js` 全绿；`bun script/iosFramework.js <宿主 dylib> --out /tmp/x.framework` 后用 `plutil -p` 与 `ls -R` 抽查结构。
- 本机（B 段）：iOS 模拟器目标 `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 组包；`codesign -dv` 看签名，`plutil -p` 看 `Info.plist`。
- 真机（B/D 段）：`codesign --verify` 加描述文件后安装启动一次，均无授权启动成功；插件 framework 加载并调通一个同步函数；包内资源清单断言（内嵌模式无外置 pak/snapshot/ICU 文件）。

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
- `./engine/src/base/apple/bundle_locations.mm:55-60`
- `./engine/src/ios/web/content/BUILD.gn:9`
- `./embed/plugin/plugin_host.cc:436`
- `./embed/client/content_main_delegate.cc:41-51`

## 五、验收标准与执行命令

- 本机：`bun test script/iosFramework.test.js` 全绿；`bun script/iosFramework.js <dylib> --out /tmp/demo.framework` 产出结构与 plist 正确。
- 本机：iOS 模拟器目标组包与 `codesign -dv`（自签名即可）。
- 真机（人工，D 段）：描述文件到位后 `codesign --verify` 过、安装启动、插件 framework 可调；两种资源模式各验一次。

### 甄别记录（2026-12-12）

- 分类 **B**（A 段：`script/iosFramework.js` 与其单测；真机签名属 D 段）：App 包的组装与真机安装都要 iOS 工具链与签名，本机能做的只有 framework 打包脚本——它不依赖 iOS SDK，用一个宿主 dylib 就能验目录结构与 plist。
- 前提核对：卡面说宿主「经 `base::LoadNativeLibrary` 加载，按名取 `web0_plugin_main`」，但没说 iOS 的查找路径；`plugin_host.cc:436` 的 iOS 分支是 `<exe>/plugin/<模块>/<模块>.framework/<模块>`，框架名与二进制名都是模块名（不带 `web0_`），已补。
- 前提核对：`script/iosFramework.js` 不存在，属本卡新增，目标文件补 `script/iosFramework.test.js`；`script/` 下的入口按 `./skill/js.md` 要 shebang 与 100755，脚本只做四件事，不引入签名与 plist 库。
- 前提核对：资源路径不用改代码——`PakPath()` 的 Apple 分支落到 `NSBundle.mainBundle`（`base/apple/bundle_locations.mm:55-60`），App 包根目录即可；卡面原来没写这一条，已补。
- 前提核对：`ios_app_bundle`（`rules.gni:266`）、`content_shell` 的 `ios_app_bundle`（`:685`）、`ios_app_ipa`（`:710`）与三个 `browserkit_extension`（`:736-750`）行号有效。
- 修订：补 framework 的宿主路径与目标文件；把「分发形态的取舍」明确推给 1203 并标 D；验收拆「本机脚本」「本机模拟器组包」「真机签名」。
- 顺序：先做 A 段的 `iosFramework.js` 与单测（本机，分钟级），再做模拟器组包；真机安装等 1101 的 go 与描述文件。
