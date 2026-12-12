# 0704 ICU 数据子集

目标包: patch, script
目标文件: ./patch/rule/icuTrim.js, ./patch/lib/ruleRegistry.js, ./script/icuSubset.js
前置依赖: 0403, 0404

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：ICU 数据子集要改上游数据构建并实编。

- 前提核对：`v8_maybe_icu` 在 `v8_enable_i18n_support = false` 时为空；`v8/BUILD.gn` 在 `v8_enable_temporal_support && !v8_enable_i18n_support` 时把 zoneinfo 烘进二进制；Blink platform 无条件依赖 `//third_party/icu` 并拷 `icudtl.dat`；content 启动走 `InitializeICU()`/`InitializeICUWithFileDescriptor()`。
- 前提不成立已重写：卡面说「`third_party/icu` 在 DEPS 仓库，本检出读不到」不成立：本检出就有 `third_party/icu/BUILD.gn`、`config.gni`、`filters/*.json` 与 `scripts/make_data_all.sh`。数据子集用上游的 `ICU_DATA_FILTER_FILE` + `filters/<name>.json` 机制，不新写过滤算法；`script/icuSubset.js` 生成 filter json，补丁把 `ICU_DATA_FILTER_FILE` 交给上游 data action。
- 已修：`icu_use_data_file = false`（0404）时数据走 `ICU_UTIL_DATA_STATIC`，子集在 `icudtl.dat` 生成阶段就决定，仓库里不放数据副本；「压到 1 MB 以内」改为目标，实测数字进 `issue/baseline_mac.md`。
- 结论：前提不成立已重写（数据构建方式）。

## 一、闭环目标

不开 `intl-icu` 的构型用只含基础 Unicode 属性、折行与 en-US 的 ICU 数据子集替换全量 icudtl.dat（约 10 MB），压到 1 MB 以内；开启时恢复全量。ICU4X 替代路线废弃：`v8_enable_ecma402_icu4x` 只覆盖 Intl.PluralRules 一个组件，Blink 自身必须用 ICU，不构成替代。

## 二、核心设计与规范要求

1. 依赖事实：`intl-icu` 关闭（`v8_enable_i18n_support = false`）后 V8 的 `v8_maybe_icu` group 变空、intl 源文件移除，V8 不再链接 ICU；但 Blink platform 无条件 deps `//third_party/icu` 并拷贝 icudtl.dat，content 启动即 `base::i18n::InitializeICU()`——icudtl.dat 仍必须随二进制（`ICU_UTIL_DATA_STATIC`）或文件提供。
2. 第一步核实构建方式：`third_party/icu` 就在本检出里，`icudtl.dat` 由 `third_party/icu/BUILD.gn` 的数据目标生成，过滤入口是 `ICU_DATA_FILTER_FILE` 与 `filters/<name>.json`（`scripts/make_data_all.sh` 的用法）。同批核实 Android 精简 ICU 数据的先例（`filters/android.json`）。
3. 子集口径：只保留 UTF-8/UTF-16 转换、Unicode 基础字符属性、折行与 en-US locale；剔除 legacy charset 转换表与小语种排序、本地化数据。`script/icuSubset.js` 生成过滤清单（对照现有 `common.json`/`android.json` 的字段），写到构建目录而非改上游树；`patch/rule/icuTrim.js` 给 `third_party/icu/BUILD.gn` 的数据 action 加 `ICU_DATA_FILTER_FILE` 环境变量（受 `web0_intl_icu` 控制），不自己实现数据裁剪。
4. 装配：无 `intl-icu` 构型默认走 zstd 内嵌或 `ext-res` mmap（0404）加载子集；开启时打包上游全量 `icudtl.dat`。子集在 `icudtl.dat` 生成时决定，仓库里不放数据副本；装载器归 0404。
5. 与 0403 的耦合：temporal 开着时非 i18n 构建仍把 zoneinfo64.res 烘进二进制，`intl-icu` 关闭的构型应连 `v8_enable_temporal_support` 一起关。

## 三、测试

- 无 `intl-icu` 构型：中英文混排、emoji 显示、日期基础格式正常，ICU 数据净体积小于 1 MB。
- 开 `intl-icu`：全量 `Intl` 与多语言折行恢复。

## 四、相对参考路径

- `./engine/src/v8/gni/v8.gni`（`v8_enable_i18n_support`、`v8_enable_temporal_support`）
- `./engine/src/v8/BUILD.gn`（`group("v8_maybe_icu")`、`if (v8_enable_temporal_support && !v8_enable_i18n_support)` 的 zoneinfo）
- `./engine/src/v8/src/objects/js-plural-rules-internal.cc`（ICU4X 只覆盖 PluralRules 的证据）
- `./engine/src/third_party/icu/BUILD.gn`（`icudtl.dat` 的数据目标与 `if (icu_use_data_file)`）
- `./engine/src/third_party/icu/config.gni`（`icu_use_data_file`、`icu_use_stub_data`）
- `./engine/src/third_party/icu/filters/`（`common.json`、`android.json` 等过滤清单）
- `./engine/src/third_party/icu/scripts/make_data_all.sh`（`ICU_DATA_FILTER_FILE` 的用法）
- `./engine/src/third_party/blink/renderer/platform/BUILD.gn`（无条件依赖 `//third_party/icu` 与 `copy_icudata`）
- `./engine/src/base/i18n/icu_util.h`（`InitializeICU` 与 fd 入口）
- `./engine/src/content/app/content_main_runner_impl.cc`（启动时的 ICU 初始化）

## 五、验收标准与执行命令

- 子集构型：中英文混排、emoji 显示、日期基础格式正常，`icudtl.dat` 的净体积小于 1 MB（量法：`ls -l engine/out/<build_key>/icudtl.dat`，内嵌模式下量生成的头文件数组长度）；数字记入 `issue/baseline_mac.md`。
- 开 `intl-icu`：全量 `Intl` 与多语言折行恢复；两种构型都能启动与排版。
- `script/icuSubset.js` 的 filter json 与上游 `make_data_all.sh` 的输出可复现；`bun patch.js --check --root ./engine/src` 零漂移。
