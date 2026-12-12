# 0601 图像格式原子裁剪 patch/imgDecoder.js

目标包: patch
目标文件: ./patch/rule/imgDecoder.js, ./patch/lib/ruleRegistry.js
前置依赖: 0504

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：改 Blink 的 sources/deps 与工厂分派，必须链接并跑三种构型。

- 前提核对：`image-decoders/BUILD.gn` 的 `component("image_decoders")` 无条件列六格式；`//third_party:jpeg`、`//third_party/libwebp` 在 deps；ICO 由 `ico_image_decoder.cc` include `png/png_image_decoder.h` 并用 `BMPImageReader`；`img-ico` 已蕴含 `img-png` 与 `img-bmp`；`embed/web0.gni` 已生成 `web0_img_*`。
- 已修：`./patch/imgDecoder.js` → `./patch/rule/imgDecoder.js`，补 `patch/lib/ruleRegistry.js` 登记。
- 已修：第 6 条把 `skia/BUILD.gn` 的 `rust_*_ffi` 一起裁，与 0504 冲突。改为：Skia 侧的 Rust 解码目标由 0504 的 `patch/rule/rustDecoder.js` 处理，本卡只裁 Blink 的 `image_decoders` 与 `CreateByMimeType`，两卡不重叠。
- 已修：删掉「全关整段剔除」的整目录做法：ICO 依赖 `bmp/bmp_image_reader.*`（`img-ico` 蕴含 `img-bmp`，但 BMP 解码器与 BMP reader 是两组源），按符号分条，不整目录删。
- 结论：内容过期已修（前提成立）。

## 一、闭环目标

`patch/rule/imgDecoder.js` 把 Blink 无条件编译的六种图像解码器 PNG、JPEG、WebP、GIF、BMP、ICO 拆成受 `web0_img_*` 控制的原子特性；Skia 侧的 `rust_*_ffi` 解码目标与 C 回退由 0504 的 `patch/rule/rustDecoder.js` 处理，本卡不改 `skia/BUILD.gn`。AVIF 与 JXL 上游已有 `enable_dav1d_decoder` 与 `enable_jxl_decoder` 开关，归 0402，不在本卡。

## 二、核心设计与规范要求

1. 六个特性变量 `web0_img_png` / `img_jpeg` / `img_webp` / `img_gif` / `img_bmp` / `img_ico` 由 `embed/web0.gni` 提供（`bun script/gnGen.js --gen` 生成）；补丁用 `insertAfter` 给被改文件加 `import("//web0/web0.gni")`。补丁常驻，特性开关只翻 `args.gn`。
2. `image-decoders/BUILD.gn` 的 `component("image_decoders")` 无条件 sources 覆盖全部六格式：对每个格式用 `remove` 删走 sources/deps 条目，`insertAfter` 补 `if (web0_img_<格式>)` 条件块；`//third_party/libwebp` 只挂进 webp 块。`img-bmp` 关时保留 `bmp/bmp_image_reader.*`（ICO 用），只删 `bmp_image_decoder.*` 与 `bmp_decoder_factory.*`。
3. ICO 硬依赖 PNG 与 BMP：`ico_image_decoder.cc` include `png/png_image_decoder.h`，内嵌位图用 `BMPImageReader` 解码。`img-ico` 在特性表里蕴含 `img-png` 与 `img-bmp`（总纲第四节已声明），GN 条件不嵌套，靠蕴含保证组合合法。
4. JPEG 与 ICO 各有 Rust 实现（`jpeg_rust_image_decoder.cc`、`ico_rust_image_decoder.cc`）。`kRustyJpegFeature`/`kRustyIcoFeature` 是运行期选择器，默认值与 C 回退的裁剪归 0504；本卡的格式开关只管哪些格式进 Blink，两卡不在同一段上重叠：0504 改工厂分派与 Skia 的 deps，本卡改 `image_decoders` 的 sources。
5. `image_decoder.cc` 的 `CreateByMimeType` if/else 分派链没有编译期条件，各格式分支用 `wrapGuard` 包 `#if BUILDFLAG(WEB0_IMG_<格式大写>)`，文件 deps 追加 `//web0` 的 buildflags 目标。
6. Skia 侧的 `rust_*_ffi` 解码目标与 `//third_party:jpeg` 不归本卡（0504 的 `patch/rule/rustDecoder.js` 处理）；本卡只改 Blink 的 `image-decoders` 与 `CreateByMimeType`，避免两个补丁模块改 `skia/BUILD.gn` 的同一段。
7. 规则 `id` 用 snake_case、按模块前缀命名；三态状态记 `engine/patch_state.json`，源码不留注释。

## 三、测试

- 三种构型加载测试页：全关、仅 `img-png`、`img-png + img-gif`。未启用格式不编入符号、`CreateByMimeType` 对应分支预处理后消失，加载该格式图片走 onerror。
- 六开关翻转组合 `gn gen` + `ninja` 全部编过，`bun patch.js --check` 全树同态零漂移；`gn desc ... image_decoders sources` 与开关一致。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn`（`component("image_decoders")` 的 sources/deps 与 AVIF/JXL 条件块）
- `./engine/src/third_party/blink/renderer/platform/image-decoders/image_decoder.cc`（`CreateByMimeType` 的分派链）
- `./engine/src/third_party/blink/renderer/platform/image-decoders/ico/ico_image_decoder.cc`（PNG 与 `BMPImageReader` 依赖）
- `./engine/src/third_party/blink/renderer/platform/image-decoders/bmp/bmp_image_reader.cc`（ICO 共用）
- `./engine/src/third_party/blink/renderer/platform/image-decoders/jpeg/jpeg_decoder_factory.cc`（Rust/C 分派）

## 五、验收标准与执行命令

- 三种构型编译链接通过，体积差记录归档；`bun patch.js --check --root ./engine/src` 返回 0。
- `gn desc engine/out/<build_key> //third_party/blink/renderer/platform/image-decoders:image_decoders sources` 在关闭某格式后不含该格式的 decoder/factory 源，但 `img-bmp` 关闭时仍含 `bmp/bmp_image_reader.cc`。
