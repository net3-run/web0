# 0402 Tier A 媒体与文档原生 GN 开关

目标包: script
目标文件: ./script/featureTable.js, ./script/gnGen.test.js
前置依赖: 0105, 0401

## 一、闭环目标

把媒体、图像与文档类中真实可设的上游 `declare_args` 参数接入 `featureTable.js`：`img-jxl`、`img-avif`、`pdf`、`printing`、`media-proprietary` 五个特性默认关闭、开启即编入。实测（2026-12-08）后两者的参数在桌面上被根构建图锁住，`pdf` 更是根本不在 `//content` 的链接图里，本卡只落下图像与专利编解码三条映射，PDF 与打印改由解锁补丁处理。原卡的 `blink_enable_devtools`、`enable_spellcheck`、`enable_web_speech` 三条映射不成立，移出本卡。

## 二、核心设计与规范要求

1. 特性到参数映射（全部 `declare_args`，零补丁，符合 Tier A 定义）：
   - `img-jxl` → `enable_jxl_decoder`（Blink renderer config，上游默认 true，生成器按特性反向写）。
   - `img-avif` → `enable_dav1d_decoder`（media 侧，上游默认 `use_blink`）；`enable_av1_decoder` 派生自它，不单独写。
   - `pdf`、`printing`：暂不写参数，原因见第 6 条。`enable_pdf_ink2`、`enable_pdf_save_to_drive`、`enable_print_preview`、`enable_oop_printing` 都派生自 `enable_pdf` 与 `enable_printing`，解锁后也不单独写。
   - `media-proprietary` → `proprietary_codecs` 加 `ffmpeg_branding = "Chrome"`，两者绑成一个原子映射，成对写入。
2. `ffmpeg_branding` 定义在 third_party/ffmpeg（DEPS 仓库）；src 侧有互斥断言：`proprietary_codecs && media_use_ffmpeg` 时禁止 `ffmpeg_branding = "Chromium"`。开 `media-proprietary` 而漏写 branding 会在 gn gen 报错，映射绑定就是防这个。
3. 移除的三条映射及去向：`blink_enable_devtools` 全仓不存在；`enable_spellcheck` 是 spellcheck_build_features.gni 里的普通赋值（整个文件没有 declare_args），`args.gn` 设不进；`enable_web_speech` 不存在，speech 归 0604。devtools 前端资源裁剪与 spellcheck 归 0606 的 `patch/upstreamFlag.js`。
4. 未开启时的剔除面：`enable_jxl_decoder = false` 摘掉 jxl_image_decoder.cc 与 jxl_rs 依赖；`enable_dav1d_decoder = false` 摘掉 avif_image_decoder.cc 与 crabbyavif 依赖；`media-proprietary` 关闭时 `proprietary_codecs = false`，branding 留在上游默认。
5. PDF 与打印的真实情况（`gn path` 与构建闭包实测）：
   - `//pdf:pdf` 到 `//blink_webview` 没有路径，`//content` 只在测试支持里引用 `//pdf:buildflags`。PDF 查看器是 Chrome 层的插件，`//content` 自己不链接 PDFium，所以 `pdf` 关闭是 `//content` 构建的本来状态；`pdf` 开启要做的是客户端自己链接 PDFium 与查看器胶水，归后续卡。
   - 桌面上 `enable_pdf = false` 过不了 `gn gen`：`chrome/browser/pdf/BUILD.gn:9` 无条件断言 `enable_pdf`，打印预览断言 `enable_print_preview`，而它要求 PDF。两个参数要等根构建图的解锁补丁，见 0401。
   - `printing` 的后端 `//printing` 在 `//content` 的链接图里，解锁后 `enable_printing = false` 才能把它与 `skia_support_pdf` 一起摘掉。

## 三、测试

- `gnGen.test.js`：三个特性的参数行；`media-proprietary` 输出必含 `ffmpeg_branding`，关闭时不写 branding；`img-jxl`、`img-avif` 关闭时输出为 false；`pdf` 与 `printing` 没有参数。
- macOS 编"全关基线"与开启 `img-jxl` 的产物，对比体积差并确认 JXL 能力随之出现或消失。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/config.gni:20`
- `./engine/src/media/media_options.gni:112`
- `./engine/src/media/media_options.gni:157`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn:85`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn:94`
- `./engine/src/pdf/features.gni:12`
- `./engine/src/printing/buildflags/buildflags.gni:13`
- `./engine/src/printing/buildflags/buildflags.gni:30`
- `./engine/src/printing/buildflags/buildflags.gni:48`
- `./engine/src/build/config/features.gni:31`
- `./engine/src/chrome/browser/pdf/BUILD.gn:9`
- `./engine/src/chrome/browser/ui/webui/print_preview/BUILD.gn:11`
- `./engine/src/content/test/BUILD.gn:1999`
- `./engine/src/media/BUILD.gn:93`

## 五、验收标准与执行命令

- `bun test script/` 全绿；关闭上述全部特性后客户端编译通过且页面正常。
