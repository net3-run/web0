# 0601 图像格式原子裁剪 patch/imgDecoder.js

目标包: patch
目标文件: ./patch/imgDecoder.js
前置依赖: 0504

## 一、闭环目标

`patch/imgDecoder.js` 把 Blink 无条件编译的六种图像解码器 PNG、JPEG、WebP、GIF、BMP、ICO 拆成受 `blink_wv_img_*` 控制的原子特性，并把 Skia 侧无条件编入的 `rust_*_ffi` 解码目标纳入同一组开关。AVIF 与 JXL 上游已有 `enable_dav1d_decoder` 与 `enable_jxl_decoder` 开关，归 0402，不在本卡。

## 二、核心设计与规范要求

1. 六个特性变量 `blink_wv_img_png` / `img_jpeg` / `img_webp` / `img_gif` / `img_bmp` / `img_ico` 由 `embed/blink_wv.gni` 提供（0105 生成）；补丁用 `insertAfter` 给被改文件加 `import("//blink_webview/blink_wv.gni")`。补丁常驻，特性开关只翻 `args.gn`。
2. `image-decoders/BUILD.gn` 的 `component("image_decoders")` 无条件 sources 覆盖全部六格式：对每个格式用 `remove` 删走 sources/deps 条目，`insertAfter` 补 `if (blink_wv_img_<格式>)` 条件块；`//third_party/libwebp` 只挂进 webp 块。
3. ICO 硬依赖 PNG 与 BMP：`ico_image_decoder.cc` include `png/png_image_decoder.h`，内嵌位图用 `BMPImageReader` 解码。`img-ico` 在特性表里蕴含 `img-png` 与 `img-bmp`（总纲第四节已声明），GN 条件不嵌套，靠蕴含保证组合合法。
4. JPEG 与 ICO 各有 Rust 双实现（`jpeg_rust_image_decoder.cc`、`ico_rust_image_decoder.cc`），随格式开关同进退；`kRustyJpegFeature` 是运行期选择器，与编译期裁剪无关。
5. `image_decoder.cc` 的 `CreateByMimeType` if/else 分派链没有编译期条件，各格式分支用 `wrapGuard` 包 `#if BUILDFLAG(BLINK_WV_IMG_<格式大写>)`，文件 deps 追加 `//blink_webview` 的 buildflags 目标。
6. `skia/BUILD.gn` 的 `deps` 与 `public_deps` 无条件挂 `rust_png_ffi`、`rust_jpeg_ffi`、`rust_bmp_ffi`、`rust_ico_ffi` 等目标，条目改为随六格式开关联动，全关整段剔除。
7. 规则 `id` 用 snake_case、按模块前缀命名；三态状态记 `engine/patch_state.json`，源码不留注释。

## 三、测试

- 三种构型加载测试页：全关、仅 `img-png`、`img-png + img-gif`。未启用格式不编入符号、`CreateByMimeType` 对应分支预处理后消失，加载该格式图片走 onerror。
- 六开关翻转组合 gn gen + ninja 全部编过，`bun patch.js --check` 全树同态零漂移。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn:11`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn:18`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn:33`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn:44`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn:80`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn:85`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/BUILD.gn:94`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/image_decoder.cc:325`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/ico/ico_image_decoder.cc:11`
- `./engine/src/third_party/blink/renderer/platform/image-decoders/ico/ico_image_decoder.cc:205`
- `./engine/src/skia/BUILD.gn:504`
- `./engine/src/skia/BUILD.gn:527`
- `./engine/src/skia/BUILD.gn:697`

## 五、验收标准与执行命令

- 三种构型编译链接通过，体积差记录归档；`bun patch.js --check --root ./engine/src` 返回 0。
