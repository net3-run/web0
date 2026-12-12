# 2010 图标生成多核并行渲染与 CDP 截图对比零解码短路

目标包: `crate/tool/icon`, `crate/dev/cdp`
目标文件: `crate/tool/icon/src/platform.rs`, `crate/tool/icon/src/svg.rs`, `crate/dev/cdp/src/compare.rs`
前置依赖: 1807

## 一、闭环目标

优化脚手架打包与视觉自动化工具链中的两处高 CPU 热点：

1. `crate/tool/icon/src/platform.rs` 为 5 端（macOS `.icns`、Windows `.ico`、Linux PNG、Android 3 形态 × 5 密度、iOS 全套 AppIcon）生成数十张高分辨率图标时全程单核串行渲染与 PNG 编码。
2. `crate/dev/cdp/src/compare.rs` 对比截图与基准图时，即使两份 PNG 字节完全一致仍先做两次完整 PNG 解码并逐像素带边界检查遍历；尺寸不一致时先 `shot.clone()` 再逐像素覆写为红色。

## 二、核心设计与规范要求

1. **`crate/tool/icon/src/platform.rs` 零新增依赖多核并行渲染**
   - `usvg::Tree` 与 `Logo` 为只读共享结构（`Send + Sync`），使用标准库 `std::thread::scope`（按 `std::thread::available_parallelism()` 控制并发度，零新第三方 crate 依赖）并行执行各目标尺寸的 `logo.render(...)` 与 PNG 编码，保持输出顺序与内容逐字节确定性一致。
   - 审视 `svg.rs:306-335` 逐像素圆角/不透明合成循环，按行切片批量处理（`chunks_exact_mut(4)`）消除 `enumerate_pixels_mut` 逐像素坐标计算与边界检查。
2. **`crate/dev/cdp/src/compare.rs` 双层快速短路**
   - **解码前字节短路**：`if golden == shot` 直接返回 `Diff { ratio: 0.0, png: None }`，在无变更的确定性离屏回归场景下跳过全部 PNG 解码。
   - **解码后整块比对短路**：解码后若 `golden.as_raw() == shot.as_raw()`（SIMD 化 `memcmp`）直接返回 `0.0`，不再进入逐像素循环；循环内改用 `chunks_exact(4)` 消除每次 `at * 4..at * 4 + 4` 边界检查。
   - **尺寸不匹配去多余克隆**：`RgbaImage::from_pixel(shot.width(), shot.height(), Rgba(RED))` 替代 `shot.clone()` + 全图覆写循环。

## 三、测试

- `crate/tool/icon` 单元测试验证并行渲染产出的全部 5 端图标文件与串行结果逐字节一致，且多核耗时明显下降。
- `crate/dev/cdp` 单元测试覆盖 PNG 字节完全相同、编码不同但像素相同、局部像素不同、以及尺寸不同四种对比路径。

## 四、相对参考路径

- `crate/tool/icon/src/platform.rs`
- `crate/tool/icon/src/svg.rs`
- `crate/dev/cdp/src/compare.rs`

## 五、验收标准与执行命令

- 5 端图标生成利用多核并行完成，零新增外部 crate 依赖。
- `compare.rs` 对相同 PNG 零解码短路返回，无多余 `shot.clone()`。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
