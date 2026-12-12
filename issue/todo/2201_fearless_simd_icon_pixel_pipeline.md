# 2201 引入 fearless_simd 向量化 icon 像素后处理、合成与多格式编码管线

目标包: `crate/tool/icon`, `Cargo.toml`
目标文件: `Cargo.toml`, `crate/tool/icon/Cargo.toml`, `crate/tool/icon/src/svg.rs`, `crate/tool/icon/src/product.rs`, `crate/tool/icon/src/codec.rs`
前置依赖: 1801, 2010, 2104

## 一、闭环目标

为 `web0_icon` 的全链路像素处理热路径引入 `fearless_simd`（安全零 `unsafe` 跨架构 SIMD，运行时通过 `Level::new()` + `dispatch!` 自动分派 `aarch64` NEON、`x86_64` AVX2/SSE4.2 与 `wasm32` simd128），消除高分辨率图标（`1024×1024`）与 Android `xxxhdpi` 启动图（`1920×3200 = 614 万` 像素）上的标量逐像素瓶颈：

1. **`svg.rs:285-323` (`finish`) 标量解预乘、圆角抗锯齿与黑底合成**：当前对每个像素逐通道执行整数除法 `(c * 255 + a / 2) / a`、逐像素 `sqrt()` 圆角 SDF 计算以及逐通道 `(c * a) / 255`。
2. **`product.rs:140-183, 247-256` (`over`/`fit` 与 `template`)**：`fit()` 对交集区域内高达数百万像素逐一做 straight-alpha Porter-Duff 混合与整数除法 `/ out_a`；`template()` 逐像素将 RGB 置零保留 Alpha。
3. **`codec.rs:21-31, 36-63, 69-104` (`png_rgb`/`bmp`/`dib`)**：`png_rgb` 逐像素裁剪 RGBA→RGB；`bmp` 逐像素白底混合并转 BGR；`dib` 逐像素 RGBA→BGRA 交换并逐位拼装 1-bit AND 透明掩码。

## 二、核心设计与规范要求

1. **工作区统一接入 `fearless_simd`**
   - 在根 `Cargo.toml` `[workspace.dependencies]` 中声明 `fearless_simd`，所有核心 SIMD 函数以泛型 `#[inline(always)] fn kernel<S: Simd>(simd: S, ...)` 编写并通过 `dispatch!(Level::new(), simd => kernel(simd, ...))` 分派，零手写 `unsafe` 内联汇编/intrinsics。
2. **`svg.rs` (`finish`) 向量化**
   - 将解预乘改为 `f32x4`/`f32x8` 向量化乘以倒数 `255.0 / a`，配合 `simd_eq`/`select` 无分支处理 `a == 0` 与 `a == 255`。
   - 圆角模式（`radius > 0.0`）按行跳过中间直线带 `dy <= inner`，在四角区域用向量化 `x_vec`（步长 4/8）批量计算 `sqrt(ox*ox + oy*oy)` 与 `clamp`。
   - `opaque` 模式使用 `u16x8` 精确近似 `((c * a + 128) + ((c * a + 128) >> 8)) >> 8` 消除整数除法，批量写出 `alpha = 255`。
3. **`product.rs` (`fit`/`over` 与 `template`) 向量化**
   - `fit()` 在 `2104` 的交集矩形裁剪基础上，对每行连续像素调用 `fearless_simd` `f32x4`/`f32x8` Porter-Duff `over` 内核，无分支处理 `sa == 0`、`sa == 255` 与半透明混合。
   - `template()` 用 `u8x16` 与常量掩码 `[0, 0, 0, 0xFF; 4]` 按位与，单条指令处理 4 个像素（16 字节）。
4. **`codec.rs` (`png_rgb`/`bmp`/`dib`) 向量化**
   - `dib()` 使用 `u8x16` 通道重排批量执行 4 像素 `RGBA → BGRA`，并用 `a.simd_eq(0)` 向量比较直接提取掩码位写入 AND mask 字节。
   - `bmp()` 按 4/8 像素批量执行白底混合与 `RGB → BGR` 重排。
   - `png_rgb()` 按 16 字节块（4 像素 → 12 字节）批量压缩写回 `Vec<u8>`。

## 三、测试

- `crate/tool/icon/tests/icon.rs` 对 `finish`（透明/半透明/圆角/不透明）、`fit`/`over`、`template`、`png_rgb`、`bmp`、`dib` 增加标量参考实现与 `fearless_simd`（强制 `Level::fallback()` 与宿主机原生 `Level::new()`）逐像素一致性测试（允许精确匹配或 1 LSB 舍入契约明确标注），并覆盖非 4/8 对齐宽度的尾部像素（如 1、3、7、15、17px）。
- 补充 `1024×1024` 与 `1920×3200` 像素管线微基准对比标量与 SIMD 吞吐。

## 四、相对参考路径

- `Cargo.toml`
- `crate/tool/icon/Cargo.toml`
- `crate/tool/icon/src/svg.rs`
- `crate/tool/icon/src/product.rs`
- `crate/tool/icon/src/codec.rs`

## 五、验收标准与执行命令

- `crate/tool/icon` 中零新增 `unsafe` 代码块，NEON / AVX2 / SSE4.2 / scalar 统一由 `fearless_simd::dispatch!` 分派。
- 所有像素输出测试在 `Level::new()` 与 `Level::fallback()` 下全绿。
- 执行 `cargo test -p web0_icon` 与 `./sh/clippy.sh` 全部通过。
