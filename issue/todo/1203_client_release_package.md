# 1203 客户端发布打包

目标包: script
目标文件: ./script/release.js, ./script/release.test.js
前置依赖: 0803, 0903, 1004, 1104, 0404

## 一、闭环目标

`bun script/release.js --target <目标> --out dist/<版本>` 把一次构建的产物整理成可分发目录：可执行文件或 `.app`、资源、应用启动脚本与页面、`plugin/`。应用自己的配置只在启动脚本里，发布包不带运行期配置文件。脚本只搬运与签名，不重新编译。

## 二、核心设计与规范要求

1. 输入是一个已经构建好的 `engine/out/<build_key>/` 目录与一个应用目录（`web0.nt`、`main.js`、`ui/`、`plugin/`）。`--build-key` 省略时按清单的 `build_key` 推导；找不到产物就报错，不猜。
2. 通用布局：`app/`（`main.js` 与 `ui/`，站点根）、`plugin/<模块>/`（应用插件与随包的内置插件，如 `tray`：crate `web0_plugin_tray`，产物 `libweb0_tray.dylib`）、`web0.pak`、`icudtl.dat`、`v8_context_snapshot.bin`。macOS 的资源在 `Contents/Resources/`，插件在 `Contents/MacOS/plugin/`（`loadPlugin` 按可执行文件目录找）；其它平台两者同级。
3. macOS：`.app` 的 `Info.plist`、`.icns`、签名。签名开 Hardened Runtime；`dylib` 模式要加载第三方签名的插件，entitlements 里写 `com.apple.security.cs.disable-library-validation`，公证接受这一条（Electron 同款），代价是加载校验被放开；`static` 模式不需要它。默认 ad-hoc 签名，`--sign-id` 才用真实身份；`--notarize` 另行调用 `notarytool`，需要 Apple ID、团队号与专用密码，属发布权限（D），没有就只产出签名包并在输出里写明未公证。
4. Windows 与 Linux：Windows 出 zip，Linux 出 AppDir 加 `.tar.zst`；系统库不进包，依赖审计沿用 0802 的口径。两端的客户端构建分别由 0903、0803 提供，未就绪时本卡只出目录骨架并报「未构建」。
5. Android：APK 用 `apksigner` 签，AAB 用树内声明的 bundletool。`engine/src/build/android/gyp/bundletool.py` 读 `third_party/android_build_tools/bundletool/bundletool.jar`，该 jar 由 `gclient runhooks` 从 CIPD 取；原生 GraalVM 二进制只有 linux-x64 版，macOS 上跑 jar 需要 JDK。工具不全时打印缺哪一件与版本要求，不静默降级。
6. iOS：`.app` 与 `.ipa` 按 `build/config/ios/ios_app_ipa.gni`、`build/config/ios/package_ipa.py` 的目录与签名口径产出；插件 framework 与宿主一起签名。iOS 客户端由 1104 提供，未就绪时只校验布局。
7. 不做自动更新，不接持续构建服务，不提供分发服务；产物在本机或 CI 的构建机上生成。目录布局与签名口径同时作为 1405 的对照，但 P14 不调用本脚本，P14 的 `web0 build` 自带打包。
8. 签名与压缩失败要带命令、文件与退出码；`--dry-run` 打印将要执行的 `codesign`、`hdiutil`、`apksigner`、`jarsigner` 命令，便于复核。

## 三、测试

- `script/release.test.js`：用临时目录夹具验证布局、`main.js` 与 `ui/` 的位置、插件目录、`--dry-run` 的命令、缺产物时的错误码；不真签名。
- macOS 本机端到端：`bun script/release.js --target mac-arm64 --out dist/` 产出 `dist/web0.app`，启动后页面加载、插件导入与 `web0:` ESM 调用正常；`codesign --verify --deep --strict` 通过；`codesign -d --entitlements :-` 在 `dylib` 模式含 `disable-library-validation`，`static` 模式不含。
- 其它平台按各自主机验收：Windows zip 解压即用，Linux AppDir 直接运行，Android APK/AAB 在真机安装，iOS IPA 在真机安装。没有主机的目标明确记「未验收」。

## 四、相对参考路径

- ./engine/src/build/config/apple/codesign.py:305
- ./engine/src/build/config/apple/codesign.py:700
- ./engine/src/build/config/android/rules.gni:3618
- ./engine/src/build/android/gyp/bundletool.py
- ./engine/src/build/config/ios/ios_app_ipa.gni
- ./engine/src/build/config/ios/package_ipa.py

## 五、验收标准与执行命令

- `bun test release`（或 `./test.sh`）全绿。
- `bun script/release.js --target mac-arm64 --out dist/` 产出可运行的 `dist/web0.app`；`codesign --verify --deep --strict dist/web0.app` 通过。
- Windows、Linux、Android、iOS 的产物是人工/CI 步骤，在 0803、0903、1004、1104 归档后各跑一次；公证是 D，需开发者证书与专用密码。

### 甄别记录（2026-12-12）

- 分类 **B**（签名/公证部分 **D**）：macOS 的 `.app` 本机能出，但卡覆盖五平台发布形态，Windows/Linux/Android/iOS 都要其它平台与工具链；公证另需 Apple 开发者权限。
- 前提核对：`script/release.js` 不存在，属本卡新增；`codesign.py:305`/`:700`、`rules.gni:3622`、`ios_app_ipa.gni`、`package_ipa.py` 都在，行号有效；Android 的 bundletool 不是「树内带全」，而是 `third_party/android_build_tools/bundletool/3pp` 声明、`gclient runhooks` 从 CIPD 取 jar，且原生二进制只有 linux-x64；`disable-library-validation` 不影响公证，结论已写进正文。
- 依赖现状：前置的 0404、0803、0903、1004、1104 都还在 todo，目前只有 macOS 客户端；所以本卡先做脚本与 macOS 端到端，其余平台等各自客户端卡。
- 修订：目标包去掉 `embed`（目标文件只有 `script/release.js`）；删掉两条旧问题（AAB 工具、entitlements 与公证），改成上述结论；删掉「P14 以本卡为底层规范」的强绑定，改为对照关系；补上内置托盘插件进 `plugin/` 的口径。
- 顺序：先做脚本与布局测试（本机，分钟级），再在 macOS 上出第一个可运行 `.app`；其余平台与公证随 0803/0903/1004/1104 和证书到位逐个补。
