# 0404 资源 zstd 内嵌与 ext-res mmap 加载

目标包: embed, script
目标文件: ./embed/res/res_loader.h, ./embed/res/res_loader.cc, ./patch/rule/resEmbed.js, ./patch/lib/ruleRegistry.js, ./embed/BUILD.gn
前置依赖: 0201, 0203

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：改 `icu_use_data_file`/`v8_use_external_startup_data` 与新增装载器，必须完整构建并跑空目录验证。

- 前提核对：headless 的 `InitializeResourceBundle` 仍先 `InitSharedInstanceWithBuffer` 再 `AddDataPackFromBuffer`；`base/i18n/icu_util.h` 只有 `ICU_UTIL_DATA_STATIC` 与 fd 两个入口；`v8_use_external_startup_data` 默认 `!is_ios`（`v8/gni/v8.gni`）。
- 已落地（本卡之前）：`embed/BUILD.gn` 的 `repack("pak")` 已按 `web0_devtools`/`web0_webrtc` 条件装 devtools 与 webrtc 资源，`bundle_data("web0_resources")` 已按 `icu_use_data_file`/`v8_use_external_startup_data` 决定拷不拷 `icudtl.dat` 与 `snapshot_blob.bin`；本卡只补「全部内嵌」这一半。
- 已修：`icu_use_data_file` 的默认值不在 DEPS 仓库，就在本检出的 `third_party/icu/config.gni`（默认 true），删掉「同步后核实」的待办。
- 已修：`./patch/resEmbed.js` → `./patch/rule/resEmbed.js`；macOS 没有 memfd，ICU 的解压落点写死为 `base::File` 的临时 fd，不再写「memfd/临时文件兜底」。
- **甄别补记（2026-12-13 第二轮）**：`patch/rule/` 现只有 buildMount/contentGn/iosBlink/singleProcess/v8InitHook 五个规则，`resEmbed.js` 不存在、`patch/lib/ruleRegistry.js` 的 `MODULE_LI` 也未登记——上一行「并登记 registry」指的是本卡要做的事，不是已完成事实；认领时勿把它当就绪状态。其余事实核过全部命中（headless 内嵌样板 `headless_content_main_delegate.cc:60/:122-125`、`headless/BUILD.gn:113/:701`、`third_party/icu/config.gni:15`、`v8/gni/v8.gni:48/:336-339`、`embed/BUILD.gn:662-680` 条件拷贝）。验收需内嵌与 `ext-res` 两次全量重编，小时级。
- 已修：`PakPath()` 在 macOS 只查 bundle 的 `Resources/`（`base::apple::PathForFrameworkBundleResource`），其他平台走 `DIR_ASSETS`；`ext-res` 沿用这两条路径，不加 `--res-dir` 一类新开关（入口即配置，资源目录不是应用配置）。
- 结论：内容过期已修（前提成立，pak 条件打包已落地）。

## 一、闭环目标

`.pak` 资源、V8 snapshot 与 ICU 数据双模式装载：默认 zstd 压缩内嵌进库，单二进制零外置文件；`ext-res` 特性改为外置 mmap 零拷贝。ICU 与 V8 snapshot 没有内存装载入口，内嵌路径必须落到 fd 或编译期数组。

## 二、核心设计与规范要求

1. pak 内嵌样板取自 headless：`HEADLESS_USE_EMBEDDED_RESOURCES` 下 `InitializeResourceBundle` 先 `InitSharedInstanceWithBuffer` 再紧跟 `AddDataPackFromBuffer`，两步必须连续完成；ResourceBundle 非线程安全，只能在启动单线程阶段调用。构建侧由 repack 汇总各组件 pak，`embedded_resource_pack_data` 用 embed_data.py 生成 C 数组。条件打包已在 `embed/BUILD.gn` 的 `repack("pak")` 里（`web0_devtools`、`web0_webrtc` 两处），`patch/rule/resEmbed.js` 只补 zstd 压缩与 C 数组生成。
2. ICU 没有内存加载 API，`base/i18n` 只暴露两种入口：数据编入二进制（`ICU_UTIL_DATA_STATIC`）或文件 fd 映射（`InitializeICUWithFileDescriptor`）。`icudtl.dat` 是否落盘由 `icu_use_data_file` 决定（声明在 `third_party/icu/config.gni`，默认 true；mac 的 `bundle_data` 显式判它）。本卡写 `icu_use_data_file = false`；zstd 内嵌解压后写一个 `base::File` 的临时 fd 再交给 `InitializeICUWithFileDescriptor`，与 Android 从 APK assets 拿 fd 的用法同构。
3. V8 snapshot：`v8_use_external_startup_data = false` 时 mksnapshot 生成 snapshot.cc 编入二进制，产物不含 snapshot_blob.bin；上游默认 `!is_ios`，全平台显式写 false。
4. `embed/res/res_loader.cc` 启动时一次性 zstd 解压：pak 直接 `AddDataPackFromBuffer`；ICU 走 fd；snapshot 无运行期动作。解压失败以数值错误码终止启动，不静默回退外置文件。
5. `ext-res` 模式禁止内嵌数组：pak、`snapshot_blob.bin`、`icudtl.dat` 从资源目录直接 mmap（mac 上是 bundle 的 `Resources/`，其他平台是 `DIR_ASSETS`）；与 zstd 内嵌互斥，按特性二选一。
6. zstd 压缩在构建期由 `patch/rule/resEmbed.js` 完成（生成头文件数组），运行期不解压 pak 到磁盘。

## 三、测试

- macOS 编默认内嵌模式，单二进制拷到空目录独立运行：页面渲染、V8 启动、Intl 功能正常，证明 pak/snapshot/ICU 全部自含。
- `ext-res` 模式下删掉任一外置资源文件应报数值错误码，补齐后恢复；资源目录不给时报错而不回退到 bundle。

## 四、相对参考路径

- `./engine/src/headless/lib/headless_content_main_delegate.cc`（`InitializeResourceBundle` 的内嵌分支）
- `./engine/src/headless/BUILD.gn`（`embedded_resource_pack_data` 的 action 与 `HEADLESS_USE_EMBEDDED_RESOURCES`）
- `./engine/src/build/args/headless.gn`（`icu_use_data_file`、`v8_use_external_startup_data`）
- `./engine/src/base/i18n/icu_util.h`（`ICU_UTIL_DATA_STATIC`、`InitializeICUWithFileDescriptor`）
- `./engine/src/base/i18n/icu_util.cc`（fd 与静态数据两条路径）
- `./engine/src/third_party/icu/config.gni`（`icu_use_data_file` 的声明）
- `./engine/src/third_party/icu/BUILD.gn`（`if (icu_use_data_file)` 的 `icudtl.dat` 目标）
- `./engine/src/v8/gni/v8.gni`（`v8_use_external_startup_data`）
- `./engine/src/v8/BUILD.gn`（`v8_use_external_startup_data` 的 snapshot 目标）

## 五、验收标准与执行命令

- 单二进制客户端拷贝至 `/tmp` 的空目录脱离任何外部 `.pak`/`.bin`/`.dat` 仍能渲染；`./engine/src/gin/v8_initializer.cc` 的 bundle-only 查找不再命中外置文件（缺任一资源时启动报错，不退化为读外置）。
- `ext-res` 模式在资源目录齐全时正常启动，删任一文件报数值错误码；`bun patch.js --check` 通过。
- 构建两次（内嵌与 `ext-res`），产物差与启动时间记入 `issue/baseline_mac.md`。
