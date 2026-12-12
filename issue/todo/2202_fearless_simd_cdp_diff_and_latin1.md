# 2202 Fearless SIMD 加速 CDP 截图像素比对与插件 Arena Latin-1 转码

目标包: `crate/dev/cdp`, `crate/sdk/plugin`
目标文件: `crate/dev/cdp/Cargo.toml`, `crate/dev/cdp/src/compare.rs`, `crate/sdk/plugin/Cargo.toml`, `crate/sdk/plugin/src/arena.rs`
前置依赖: 1801, 1803, 2010, 2201

## 一、闭环目标

将 `fearless_simd` 应用于仓库中其余两处高吞吐字节/像素扫描热路径，实现零 `unsafe` 的多架构 SIMD 加速：

1. **`crate/dev/cdp/src/compare.rs:29-68` 高分辨率截图逐像素比对**：在 `2010` 补齐解码前字节短路后，一旦截图存在差异（如 Retina 4K `2560×1600 = 410 万` 像素 / 16.4MB RGBA），仍需逐 4 字节切片比对并构造标红差异图。
2. **`crate/sdk/plugin/src/arena.rs:47-63` (`retain_latin1`) V8 Fast Call 字符串热路径**：每次 V8 Fast API 传入 `FastOneByteString` 都会对字节切片做两趟标量循环（第一趟逐字节统计 `is_ascii()` 算目标长度，第二趟逐字节展开为 UTF-8）。现实中绝大多数 JS 字符串（标识符、路径、URL、JSON）为纯 ASCII，两趟标量扫描与逐字节 `push` 浪费显著。

## 二、核心设计与规范要求

1. **`cdp/src/compare.rs` 向量化像素比对与无分支标红**
   - 解码后以 `u32x4`（16B）或 `u32x8`（32B）块遍历 `golden` 与 `shot` 的 RGBA 缓冲：
     - 用 `eq = golden_v.simd_eq(shot_v)` 一次比较 4/8 个像素；当块内全相等时零分支跳过，不触发 `marked` 延迟分配或写入。
     - 发现首个差异块时一次性克隆 `shot` 初始化 `marked`，后续差异块直接累加差异像素数，并用 `eq.select(shot_v, red_v)` 无分支批量写入标红像素。
   - 尾部不足 4/8 像素的余数沿用标量收尾，保证任意分辨率精确一致。
2. **`sdk/plugin/src/arena.rs` (`retain_latin1`) SIMD ASCII 快路径与块拷贝**
   - 对长度 ≥ 16 字节的输入调用 `fearless_simd` `u8x16` 扫描高位 `chunk & 0x80`：
     - **纯 ASCII 快路径**：整段无高位字节时，单趟判定后直接 `copy_from_slice` 写入 `1803` 的复用 bump slab，彻底省去第二趟扫描与逐字节编码。
     - **混合 Latin-1 路径**：在首个非 ASCII 块之前的所有纯 ASCII 前缀直接整块拷贝，仅对含 `>= 0x80` 的块展开两字节 UTF-8。
   - 长度 < 16 字节的短字符串直接走标量快路径，避免 SIMD 分派开销大于收益。

## 三、测试

- `crate/dev/cdp/tests/cdp.rs`（及 `compare.rs` 单测）验证全同图、单像素差异（首/中/尾像素）、整图差异与非对齐宽度（如 1、3、5、17px）下，`Level::new()` 与 `Level::fallback()` 产出的 `ratio` 与标红 PNG 逐字节一致。
- `crate/sdk/plugin` 单测覆盖纯 ASCII（0B、7B、16B、63B、4KB）、纯非 ASCII（`0x80..=0xFF`）与混合位置边界（第 0、15、16、31、32 字节为非 ASCII）下的 `retain_latin1` UTF-8 输出正确性。

## 四、相对参考路径

- `crate/dev/cdp/Cargo.toml`
- `crate/dev/cdp/src/compare.rs`
- `crate/sdk/plugin/Cargo.toml`
- `crate/sdk/plugin/src/arena.rs`

## 五、验收标准与执行命令

- `compare.rs` 与 `arena.rs` 均零新增 `unsafe` 代码块，通过 `fearless_simd::dispatch!` 自动适配 NEON / AVX2 / SSE4.2 / scalar。
- 4K 截图有差异比对与大段纯 ASCII `retain_latin1` 吞吐显著高于原标量实现。
- 执行 `cargo test -p web0_cdp -p web0_plugin` 与 `./sh/clippy.sh` 全部通过。
