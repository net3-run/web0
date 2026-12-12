# 0504 Rust 解码器设为默认并裁除 C 回退

目标包: patch, script
目标文件: ./patch/rule/rustDecoder.js, ./patch/lib/ruleRegistry.js, ./script/lib/featureTable.js
前置依赖: 0402

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：裁 C 回退要改 Skia/Blink 源码并逐像素回归。

- 前提核对：`skia/BUILD.gn` 无条件挂 `rust_png_ffi`/`rust_jpeg_ffi`/`rust_ico_ffi`/`rust_bmp_ffi` 与对应 `_cpp` 包装；Blink 的 `jpeg_rust_image_decoder.cc`、`ico_rust_image_decoder.cc` 在静态 sources；`kRustyJpegFeature`（`skia/rusty_jpeg_feature.cc`）与 `kRustyIcoFeature`（`third_party/blink/common/features.cc`）都是 `FEATURE_DISABLED_BY_DEFAULT`；两个工厂按 feature 分派。
- 已修：`./patch/rustDecoder.js` → `./patch/rule/rustDecoder.js` 并登记 registry。
- 已修：`//third_party:jpeg` 的消费方不止 `image-decoders/BUILD.gn`，`skia/BUILD.gn` 自己也挂 codec 依赖；裁 decode 路径前先 `gn desc <out> //skia:skia deps --all` 与 `image_decoders` 的 deps 列全部点，按符号收敛，不按一个文件的行号。
- 已修：原文「Skia 仓库内的 jpeg 编解码源与 libjpeg 引用在 DEPS 仓库，src 侧读不到」不成立：`engine/src/third_party/skia` 就在本检出里（`third_party/skia/gn/skia.gni` 都读得到），按符号直接查。
- 已修：`img-jpeg`/`img-ico` 的格式开关归 0601，本卡只改「开着的格式走 Rust」，两卡不同时改 `image-decoders/BUILD.gn` 的同一段。
- 结论：前提成立，路径与边界过期已修。

## 一、闭环目标

把图像解码默认路径切到 Rust 实现：JPEG 与 ICO 的运行期 Rust 分派默认打开，`patch/rule/rustDecoder.js` 裁掉对应 C 回退与 libjpeg-turbo 依赖，逐格式核对像素一致。PNG 底层已是 Rust，无需动作；AVIF/JXL 已有 GN 开关（0402 接入），不在本卡。

## 二、核心设计与规范要求

1. 事实基线（写进 featureTable 注释）：Skia 侧 `rust_png_ffi`、`rust_jpeg_ffi`、`rust_ico_ffi`、`rust_bmp_ffi` 无条件编入且没有开关，Blink 侧 `jpeg_rust_image_decoder.cc` 与 `ico_rust_image_decoder.cc` 在 sources 静态列表里，PNG 底层已是 Rust。Rust JPEG 与 ICO 是运行期特性且默认关闭：`kRustyJpegFeature` 与 `kRustyIcoFeature` 均 `FEATURE_DISABLED_BY_DEFAULT`，工厂按 feature 分派。
2. `patch/rule/rustDecoder.js` 常驻规则集：
   - 两处 feature 默认值改为 `FEATURE_ENABLED_BY_DEFAULT`，消除 finch 与环境变量回落 C 路径的可能。
   - JPEG 与 ICO 工厂的分派改为直连 Rust 解码器，删 if/else 回退分支。
   - image-decoders 的 sources 列表移除 C 实现 `jpeg/jpeg_image_decoder.cc(.h)` 与 `ico/ico_image_decoder.cc(.h)`，deps 移除 `//third_party:jpeg`（libjpeg-turbo 别名）——前提是 `gn desc` 证明没有第二个消费方，见第 3 条。
   - 锚点与 `expect` 以同步后的源码为准；C 符号残留由 `gn check` 与链接错误暴露，逐条修规则。
3. Skia 侧的 jpeg codec 与 libjpeg 引用：先按符号定位 `skia/BUILD.gn` 的 `//third_party:jpeg` 消费方与 `SkJpegCodec` 的引用方，本卡只裁 decode 路径，encode 与图片合成的引用保留。
4. 像素一致回归：JPEG 覆盖基线/渐进式/CMYK/EXIF 方向，ICO 覆盖多层图标（内嵌 BMP 与 PNG 帧）、256px 与压缩帧；解码结果与裁剪前产物逐像素比对，不一致的样本先保留 C 路径并记录，再评估规则收敛。
5. `img-jpeg`/`img-ico` 的格式级开关归 0601（`patch/rule/imgDecoder.js`）；本卡只解决"开着的格式走 Rust"。`img-ico` 的像素核对依赖 `img-png` 与 `img-bmp`（index.md 蕴含）。

## 三、测试

- 像素一致回归测试页跑第 4 条样本集，裁剪前后输出逐像素 diff 全零。
- `bun patch.js --check` 三态通过；裁剪后产物 `nm` 无 C 实现 `JPEGImageDecoder`/`ICOImageDecoder` 符号。

## 四、相对参考路径

- `./engine/src/skia/BUILD.gn`（`rust_png_ffi`、`rust_jpeg_ffi`、`rust_bmp_ffi`、`rust_ico_ffi` 与对应 `_cpp` 包装、`//third_party:jpeg`）
- `./engine/src/skia/rusty_jpeg_feature.cc`（`kRustyJpegFeature` 的默认）
- `./engine/src/third_party/blink/common/features.cc`（`kRustyIcoFeature` 的默认）
- `./engine/src/third_party/blink/renderer/platform/image-decoders/jpeg/jpeg_decoder_factory.cc`（`IsRustyJpegEnabled` 分派）
- `./engine/src/third_party/blink/renderer/platform/image-decoders/ico/ico_decoder_factory.cc`（`kRustyIcoFeature` 分派）
- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn`（`component("image_decoders")` 的 sources 与 deps）

## 五、验收标准与执行命令

- 像素一致回归页跑第 4 条样本集，裁剪前后逐像素 diff 全零；样本与输出留在 `/tmp`，不进仓库。
- `bun patch.js --check` 三态通过；裁剪后 `nm -m engine/out/<build_key>/web0.app/Contents/MacOS/web0 | rg 'JPEGImageDecoder|ICOImageDecoder'` 无 C 实现符号（只留 Rust 同名类或空）。
- `gn desc engine/out/<build_key> //third_party/blink/renderer/platform/image-decoders:image_decoders deps --all` 不再含 `//third_party:jpeg`，且 `gn gen`/链接通过。
