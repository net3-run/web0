# 1003 APK 与插件打包

目标包: embed
目标文件: ./embed/platform/android/BUILD.gn, ./embed/platform/android/AndroidManifest.xml, ./embed/platform/android/java/BlinkClientApplication.java
前置依赖: 0404, 1002

## 一、闭环目标

组装 `android_apk("blink_client_apk")`：`libclient.so` 与插件 `.so` 进 `lib/<abi>/`，pak、ICU 与 V8 快照进 assets，清单与调试开关落位；`client.json` 与应用网页目录放进 APK；说明 0404 两种资源模式在 APK 里的差异。

## 二、核心设计与规范要求

1. APK 组成照 content_shell_apk 的形态（`content/shell/android/BUILD.gn:218-227`）：`shared_libraries` 放 `libclient.so` 与各插件 `.so`；`android_assets` 放 pak、V8 快照与 ICU（样板 `content_shell_assets` 是 `:178-187` 的 `content_shell.pak` 加 `//gin:v8_snapshot_assets` 加 `//third_party/icu:icu_assets`）；`android_manifest` 用自己的 `AndroidManifest.xml`；`command_line_flags_file`（`:225`）供调试注入 `--single-process` 等开关。模板是 `build/config/android/rules.gni:3622` 的 `android_apk`。
2. `client.json` 与网页目录放 APK assets（`assets/client.json` 与 `assets/app/`），客户端经 `OpenApkAsset` 一类入口读：ICU 的先例是 `assets/icudtl.dat`（`icu_util.cc:128`、`:150`），locale pak 从 APK asset 打开见 `resource_bundle_android.cc:98-106`。`start` 指向 assets 内相对路径或网址。
3. 插件：Rust 插件编 `aarch64-linux-android` 与 `x86_64-linux-android` 两个 cdylib，随包进 `lib/<abi>/`；加载走 `base::LoadNativeLibrary`（`native_library.h:73`），Android 上最终是 `dlopen`（`native_library_posix.cc:35`），按名取 `blink_plugin_main`；Java 侧加载可对照 `LibraryLoader.java:574-588`。插件与引擎同版本发布、随 APK 更新：Google Play 政策禁止运行期下载原生代码（`.so`），按需分发只能走 Play Feature Delivery，本产品不用，插件随版本整包更新。
4. 16 KB 页对齐：Android 15 起上架要求；引擎与插件 `.so` 落实对齐，产物用 `readelf -l` 抽查（所用 NDK 版本的默认对齐值先核实，不足则显式加链接参数）。
5. 两种资源模式（0404）在 APK 里的差异：zstd 内嵌模式下 APK 不含外置 pak、快照与 ICU；`ext-res` 模式下三者外置成 assets，且 `android_assets` 必须 `disable_compression = true`（`content_shell_assets` 的先例 `:181`），apk 内不解压才能被直接 mmap。crwebview 的 AAR 重打包路线（`../git/crwebview/BUILD.gn:141` 的 `dist_aar`、`:147` 的 `libwebviewchromium` 依赖、`README.md:21` 的 `noCompress` 说明）只作对照，本产品不发 AAR。

## 三、测试

- 两种资源模式各出一个 APK，装 arm64 真机与 x86_64 模拟器各一次；`readelf -l` 抽查对齐；内嵌模式的 APK 内断言无 `snapshot_blob.bin` 等外置资源文件。

## 四、相对参考路径

- `./engine/src/content/shell/android/BUILD.gn:178-187`
- `./engine/src/content/shell/android/BUILD.gn:218-227`
- `./engine/src/build/config/android/rules.gni:3622`
- `./engine/src/base/i18n/icu_util.cc:128`
- `./engine/src/base/i18n/icu_util.cc:150`
- `./engine/src/ui/base/resource/resource_bundle_android.cc:98-106`
- `./engine/src/base/native_library.h:73`
- `./engine/src/base/native_library_posix.cc:35`
- `./engine/src/base/android/java/src/org/chromium/base/library_loader/LibraryLoader.java:574-588`
- `../git/crwebview/README.md:21`
- `../git/crwebview/BUILD.gn:141`
- `../git/crwebview/BUILD.gn:147`

## 五、验收标准与执行命令

- `bun script/build.js --features <列表>` 出 `engine/out/<build_key>` 后组包 `blink_client_apk`；两种资源模式安装、启动、加载页面与加载插件全部通过；对齐抽查全绿。
