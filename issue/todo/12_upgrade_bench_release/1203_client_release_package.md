# 1203 客户端发布打包

目标包: script, embed
目标文件: ./script/release.js, ./embed/res/client.json
前置依赖: 0803, 0903, 1004, 1104, 0404

## 一、闭环目标

`bun script/release.js` 把一次构建的产物整理成可分发目录：开发者带着自己的插件动态库打包发布版本。覆盖五个平台的发布形态。

## 二、核心设计与规范要求

1. 通用目录布局：可执行文件（或 `.app`）、资源（pak、ICU 数据、V8 快照；0404 的 zstd 内嵌与 `ext-res` mmap 形态按该卡的产物结构随包）、`client.json` 模板、`plugin/` 目录。`client.json` 模板由 `embed/res/client.json` 提供，字段见 0203。
2. macOS：`.app` bundle（Info.plist、图标、签名）。签名启用 Hardened Runtime；要加载第三方签名的插件动态库时，授权文件里必须有 `com.apple.security.cs.disable-library-validation`。Chromium 树里没有现成的 entitlements 组合，plist 自建，生成链路参考 `build/config/apple/codesign.py` 的 entitlements 字段处理（`codesign.py:305`）与 entitlements 文件生成（`codesign.py:700`）；该组合是否导致公证拒绝，先核实后写进文档。
3. Windows 与 Linux：zip 或 tar.gz 压缩包，解压即用；目录里只带运行必需的文件，系统库不进包（依赖审计沿用 0802 的口径）。
4. Android：APK 与 AAB。APK 由 `android_apk` 模板产物签名（`build/config/android/rules.gni:3622`）；AAB 的构建与签名工具树内是否带全，先核实，缺了就写明外部依赖与版本。
5. iOS：IPA 走树内打包链路（`build/config/ios/ios_app_ipa.gni`、`build/config/ios/package_ipa.py`）；随包的插件 framework（1103 产出）与宿主 app 一起签名。
6. 不做自动更新；分发物由开发者本机跑本卡脚本产出，不接入持续构建流水线，也不提供版本分发服务。
7. `script/release.js` 遵守 `./skill/js.md`。本卡沉淀的五平台发布目录布局、签名与精简依赖口径直接作为 P14（1404 / 1405 / 1407）预构建引擎包与 `web0 build` CLI 的底层打包规范，面向最终应用开发者的一键跨 5 端打包与交叉编译最终统一收口到 `web0` CLI。

## 三、测试

- 五平台各出一份发布目录：解压或安装后启动、页面加载、插件端到端全过。
- macOS：Hardened Runtime 开启下加载第三方签名的插件库成功；去掉该 entitlement 的对照组加载失败，报错文本记录在案。
- Android 与 iOS：签名后的包在真机安装并启动。

## 四、相对参考路径

- `./engine/src/build/config/apple/codesign.py:305`
- `./engine/src/build/config/apple/codesign.py:700`
- `./engine/src/build/config/android/rules.gni:3622`
- `./engine/src/build/config/ios/ios_app_ipa.gni`
- `./engine/src/build/config/ios/package_ipa.py`

## 五、验收标准与执行命令

- `bun script/release.js` 五平台各产出可分发目录；启动、页面加载与插件端到端全绿。
