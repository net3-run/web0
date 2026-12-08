# 0704 ICU 数据子集

目标包: patch, script, embed
目标文件: ./patch/icuTrim.js, ./script/icuSubset.js, ./embed/res/
前置依赖: 0403, 0404

## 一、闭环目标

不开 `intl-icu` 的构型用只含基础 Unicode 属性、折行与 en-US 的 ICU 数据子集替换全量 icudtl.dat（约 10 MB），压到 1 MB 以内；开启时恢复全量。ICU4X 替代路线废弃：`v8_enable_ecma402_icu4x` 只覆盖 Intl.PluralRules 一个组件，Blink 自身必须用 ICU，不构成替代。

## 二、核心设计与规范要求

1. 依赖事实：`intl-icu` 关闭（`v8_enable_i18n_support = false`）后 V8 的 `v8_maybe_icu` group 变空、intl 源文件移除，V8 不再链接 ICU；但 Blink platform 无条件 deps `//third_party/icu` 并拷贝 icudtl.dat，content 启动即 `base::i18n::InitializeICU()`——icudtl.dat 仍必须随二进制（`ICU_UTIL_DATA_STATIC`）或文件提供。
2. 第一步核实构建方式：`third_party/icu` 在 DEPS 仓库，本检出读不到，icudtl.dat 由其数据组装脚本生成；同批核实 Android 精简 ICU 数据的先例。源码同步前只定方案，不落规则。
3. 子集口径：仅保留 UTF-8/UTF-16 转换、Unicode 基础字符属性、折行与 en-US locale；剔除 legacy charset 转换表与小语种排序、本地化数据。`script/icuSubset.js` 按 ICU 的数据过滤机制生成子集，产出入 `embed/res/`。
4. 装配：无 `intl-icu` 构型默认走 zstd 内嵌或 `ext-res` mmap（0404）加载子集；开启时打包上游全量 icudtl.dat。
5. 与 0403 的耦合：temporal 开着时非 i18n 构建仍把 zoneinfo64.res 烘进二进制，`intl-icu` 关闭的构型应连 `v8_enable_temporal_support` 一起关。

## 三、测试

- 无 `intl-icu` 构型：中英文混排、emoji 显示、日期基础格式正常，ICU 数据净体积小于 1 MB。
- 开 `intl-icu`：全量 `Intl` 与多语言折行恢复。

## 四、相对参考路径

- `./engine/src/v8/gni/v8.gni:61`
- `./engine/src/v8/gni/v8.gni:321`
- `./engine/src/v8/src/objects/js-plural-rules-internal.cc:24`
- `./engine/src/v8/BUILD.gn:543`
- `./engine/src/v8/BUILD.gn:2956`
- `./engine/src/v8/BUILD.gn:7520`
- `./engine/src/third_party/blink/renderer/platform/BUILD.gn:142`
- `./engine/src/third_party/blink/renderer/platform/BUILD.gn:161`
- `./engine/src/base/i18n/icu_util.h:14`
- `./engine/src/content/app/content_main_runner_impl.cc:1067`

## 五、验收标准与执行命令

- 子集 icudtl.dat 小于 1 MB；两构型编译、启动与排版测试通过。
