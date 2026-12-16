# 1003 APK 与插件打包

目标包: embed
目标文件: ./embed/platform/android/BUILD.gn, ./embed/platform/android/AndroidManifest.xml, ./embed/platform/android/java/Web0Application.java, ./embed/client/content_main_delegate.cc
前置依赖: 0404, 1002

## 一、闭环目标

组装 `android_apk("web0_apk")`：`libclient.so` 与插件 `.so` 进 `lib/<abi>/`，pak 进 assets，应用网页目录与启动脚本 `main.js` 进 APK 并能在首启落到可读目录；调试开关落位；说明 0404 两种资源模式在 APK 里的差异。

## 二、核心设计与规范要求

1. APK 组成照 content_shell_apk 的形态（`content/shell/android/BUILD.gn:218-227`）：`shared_libraries` 放 `libclient.so` 与各插件 `.so`；`android_assets` 放 `web0.pak`、V8 快照与 ICU（样板 `content_shell_assets` 是 `:178-187` 的 `content_shell.pak` 加 `//gin:v8_snapshot_assets` 加 `//third_party/icu:icu_assets`，`disable_compression = true` 在 `:181`）；`android_manifest` 用自己的 `AndroidManifest.xml`；`command_line_flags_file`（`:225`）供调试注入开关，单进程不靠它——客户端已经在 `embed/client/content_main_delegate.cc:74-95` 自己追加。
2. pak 从 assets 读，这是本卡对共享代码的唯一改动：`PakPath()` 现在只分 Apple 与非 Apple，非 Apple 走 `DIR_ASSETS`（`embed/client/content_main_delegate.cc:41-51`），Android 上那不是 APK 里的文件。照 content_shell 的 Android 分支写：`base::android::OpenApkAsset("assets/web0.pak", &region)`（`base/android/apk_assets.h:26`），把 fd 与 region 记进 `base::GlobalDescriptors`，再 `ui::ResourceBundle::InitSharedInstanceWithPakFileRegion`（`ui/base/resource/resource_bundle.h:230`）；样板是 `content/shell/app/shell_main_delegate.cc:383-416`。
3. 应用目录：`app://` 的根是一个真实目录（`embed/client/config.h:36-39` 的 `entry_dir`，`Site` 与 `site_loader` 按 `base::FilePath` 读盘）。Android 的 `assets/app/` 不是文件，所以首启把它解到 `Context.getFilesDir()/app`，`entry_dir` 指那里，入口是 `main.js`；解包用一个「目标不存在才做」的一次性动作，不每次启动覆盖。不选「给 `Site` 加 assets 读取接口」：那要改策略与站点引擎的接口，收益只是省一次拷贝。
4. 插件：Rust 插件编 `aarch64-linux-android` 与 `x86_64-linux-android` 两个 cdylib，随包进 `lib/<abi>/`；加载走 `base::LoadNativeLibrary`（`base/native_library.h:73`），Android 上最终是 `dlopen`（`base/native_library_posix.cc:35`），宿主按 `libweb0_<模块>.so` 的名字在 `<exe 目录>/plugin/<模块>/` 找（`embed/plugin/plugin_host.cc:443`）。插件与引擎同版本发布、随 APK 更新：Google Play 政策禁止运行期下载原生代码（`.so`），按需分发只能走 Play Feature Delivery，本产品不用，插件随版本整包更新。
5. 16 KB 页对齐：Android 15 起上架要求；引擎与插件 `.so` 落实对齐，产物用 `readelf -l` 抽查（NDK r28 起默认 16 KB，本树钉的 NDK 版本在 Linux 主机上用 `readelf` 实测一次，不足则显式加链接参数）。这条是 B 段，本机做不了。
6. 两种资源模式（0404）在 APK 里的差异：zstd 内嵌模式下 APK 不含外置 pak、快照与 ICU；`ext-res` 模式下三者外置成 assets，且 `android_assets` 必须 `disable_compression = true`，apk 内不解压才能被直接 mmap。crwebview 的 AAR 重打包路线（`../git/crwebview/BUILD.gn:141` 的 `dist_aar`、`:147` 的 `libwebviewchromium` 依赖、`README.md:27` 的 `noCompress` 说明）只作对照，本产品不发 AAR。

## 三、测试

- Linux 主机（B 段）：两种资源模式各出一个 APK，装 arm64 真机与 x86_64 模拟器各一次；页面加载、`load` 生效、插件同步函数可调。
- Linux 主机（B 段）：`readelf -l` 抽查 `libclient.so` 与插件 `.so` 的 LOAD 段对齐；内嵌模式的 APK 内断言无 `snapshot_blob.bin` 等外置资源文件。
- 设备（B 段）：首启后 `filesDir/app/main.js` 在，二次启动不重解；`app://localhost/index.html` 能打开。

## 四、相对参考路径

- `./engine/src/content/shell/android/BUILD.gn:178-187`
- `./engine/src/content/shell/android/BUILD.gn:181`
- `./engine/src/content/shell/android/BUILD.gn:218-227`
- `./engine/src/build/config/android/rules.gni:3622`
- `./engine/src/content/shell/app/shell_main_delegate.cc:383-416`
- `./engine/src/base/android/apk_assets.h:26`
- `./engine/src/ui/base/resource/resource_bundle.h:230`
- `./engine/src/base/native_library.h:73`
- `./engine/src/base/native_library_posix.cc:35`
- `../git/crwebview/README.md:27`
- `../git/crwebview/BUILD.gn:141`
- `../git/crwebview/BUILD.gn:147`
- `./embed/client/content_main_delegate.cc:41-51`
- `./embed/client/config.h:36-39`
- `./embed/plugin/plugin_host.cc`（`PathOf`：插件库的路径布局）

## 五、验收标准与执行命令

- Linux 主机：`bun script/build.js --target aarch64-linux-android --features preset-full,jit` 后组包 `web0_apk`；两种资源模式各装一次，加载、`load`、插件全部通过；`readelf -l` 抽查全绿。
- 设备/模拟器（人工）：首启解包与二次启动不重解各一例。

### 甄别记录（2026-12-12）

- 分类 **B**：组包、装机、`readelf` 与两种资源模式都只能在 Linux 主机（Android 构建的硬限制，`build/config/BUILDCONFIG.gn:263`）与设备上做；本机没有 A 段。
- 前提核对：「网页目录放 APK assets，客户端经 `OpenApkAsset` 一类入口读」不成立：`Site` 与 `site_loader` 只按 `base::FilePath` 读盘（`embed/client/config.h:36-39`），`app://` 的根必须是真实目录。改成首启把 `assets/app/` 解到 `filesDir/app`，`entry_dir` 指那里；pak 反而必须走 assets，照 content_shell 的 Android 分支（`shell_main_delegate.cc:383-416`）。
- 前提核对：卡面漏了 `PakPath()` 的平台分支——`embed/client/content_main_delegate.cc:41-51` 只有 Apple 与非 Apple，Android 上 `DIR_ASSETS` 不是 APK 内的文件，不加分支会 `LOG(FATAL)`（`:84-88`）。目标文件已补 `embed/client/content_main_delegate.cc`。
- 前提核对：插件文件名在 Android 上是 `libweb0_<模块>.so`（`plugin_host.cc:443` 的 else 分支），不是任意 `.so`；卡面只写「插件 `.so` 进 `lib/<abi>/`」，已补宿主查找路径。
- 前提核对：crwebview 的 `noCompress` 说明在 `README.md:27`（原写 `:21`，那行是空行）；`BUILD.gn:141`/`:147` 有效。
- 修订：补 `disable_compression` 的精确行号（`:181`）、`readelf` 属 B 段、首启解包的两条断言；把「NDK 默认对齐值先核实」改成明确做法（r28 起默认 16 KB，实测一次决定是否显式加参数）。
- 顺序：先改 pak 的 Android 分支与 assets 布局，在 Linux 主机上出第一个 APK；再做首启解包与插件；两种资源模式与 16 KB 对齐随 0404 与 NDK 版本收尾。
