# 2010 图标生成多核并行渲染与 CDP 截图对比零解码短路

目标包: `crate/tool/icon`, `crate/dev/cdp`
目标文件: `crate/tool/icon/src/platform.rs`, `crate/dev/cdp/src/compare.rs`
前置依赖: 无

## 一、闭环目标

优化工具链两处高 CPU 热点；像素级 SIMD 不在本卡，归 2201/2202：

1. `crate/tool/icon/src/platform.rs` 为 5 端生成数十张高分辨率图标时，`macos`/`windows`/`linux`/`android`/`ios` 四个平台函数全部单核串行 `logo.render(...)` 与 `png(...)`。
2. `crate/dev/cdp/src/compare.rs` 的 `compare` 在 PNG 字节完全一致时仍两次解码并逐像素遍历；尺寸不一致时先 `shot.clone()` 再逐像素写红。

## 二、核心设计与规范要求

1. **`platform.rs` 多核并行渲染**
   - `usvg::Tree` 与 `Logo` 只读共享（`Send + Sync`），用 `std::thread::scope` 按 `std::thread::available_parallelism()` 并行执行各目标尺寸的 `logo.render(...)` 与 `png(...)`，零新增第三方 crate；输出顺序与内容逐字节确定。
   - `svg.rs` 的 `finish` 像素循环不在本卡改；2201 会在本卡之后整体重写。
2. **`compare.rs` 双层短路与去 clone**
   - 解码前：`if golden == shot` 直接返回 `Diff { ratio: 0.0, png: None }`，跳过全部解码。
   - 解码后：`golden.as_raw() == shot.as_raw()` 直接返回 `0.0`，不进逐像素循环。
   - 尺寸不一致：`RgbaImage::from_pixel(shot.width(), shot.height(), Rgba(RED))` 替代 `shot.clone()` + 全图覆写；逐像素循环的具体形态留给 2202 的 SIMD 重写，本卡只保证语义与短路。

## 三、测试

- `crate/tool/icon`：并行输出与串行输出逐字节一致，多核耗时下降。
- `crate/dev/cdp`：PNG 字节相同、编码不同但像素相同、局部像素不同、尺寸不同四条路径；短路路径不触发 `image::load_from_memory`（用计数或日志断言）。

## 四、相对参考路径

- `crate/tool/icon/src/platform.rs`
- `crate/dev/cdp/src/compare.rs`
- `issue/todo/2201_fearless_simd_icon_pixel_pipeline.md`
- `issue/todo/2202_fearless_simd_cdp_diff_and_latin1.md`

## 五、验收标准与执行命令

- 5 端图标生成使用 `std::thread::scope`，零新增外部 crate；输出与串行逐字节一致。
- `compare` 对相同 PNG 零解码返回；尺寸不一致无 `shot.clone()`。
- 执行 `cargo test -p web0_icon -p web0_cdp`、`./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`cargo test -p web0_icon -p web0_cdp` 可验）。

- 前提核对：`crate/tool/icon/src/platform.rs` 的 `macos`/`windows`/`linux`/`android`/`ios` 都是 `for ... { logo.render(...)?; png(...)? }` 串行；`crate/tool/icon/src/svg.rs` 的 `finish` 仍 `enumerate_pixels_mut`。`crate/dev/cdp/src/compare.rs` 的 `compare` 先 `image::load_from_memory` 两次，再逐像素，尺寸不同时 `shot.clone()` + `pixels_mut` 写红。
- 已修：删掉 `svg.rs` 逐像素 `chunks_exact_mut(4)` 条目（2201 会整体重写 `finish`）；删掉 `compare.rs` 循环内 `chunks_exact(4)` 条目（2202 会重写循环）；`前置依赖` 从 1807 改为无（1807 只做 svg.rs 的防御清理，不阻塞本卡）。
- 与 P22 重叠：2201 依赖本卡与 2104，2202 依赖本卡；本卡只做并行与短路，像素管线归 2201/2202，避免同一函数改两遍。
- 结论：保留，A 类。
