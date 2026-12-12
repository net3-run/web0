# 2201 用 fearless_simd 向量化 icon 的 opaque 收尾（finish）

目标包: `crate/tool/icon`
目标文件: `crate/tool/icon/Cargo.toml`, `crate/tool/icon/src/svg.rs`, `crate/tool/icon/tests/icon.rs`
前置依赖: 2010

## 一、闭环目标

`crate/tool/icon` 的像素管线里，真正值得向量化的只有 `svg.rs` 的 `finish` 在 `opaque` 模式下的收尾：`tiny-skia` 输出预乘 alpha，`opaque` 路径要对每个像素做 `channel * alpha / 255` 再强制 `alpha = 255`，除以常数 255，乘加关系固定，可以用整数 SIMD 精确重现。

其余目标的规模或形态不适合 SIMD：

- `product.rs` 的 `template` 只渲染 macOS 托盘模板，`TRAY_SIDE` 为 22，2x 为 44，像素数不足两千。
- `codec.rs` 的 `dib` 只用于 Windows 托盘的 16/32 像素帧；`bmp` 只用于安装器横幅（`WIN_BANNER_LI` 为 164×314 与 55×58）；`png_rgb` 虽是 1024²，但做的是 4 字节到 3 字节的压缩写回，受写带宽与 PNG 编码支配。
- `product.rs` 的 `over`/`fit` 对半透明像素要除以可变的 `out_a`，整数 SIMD 没有可变除数；改用 f32 倒数会破坏逐字节一致。它的主收益是交集矩形与整行拷贝，属于 2104，不是本卡。
- `finish` 的圆角 SDF 只在四角 `dx > inner && dy > inner` 的区域计算；半径 `r = radius * half`，该区域约 `0.86 * r²` 像素，1024 图标、`r=102` 时不足一万像素，标量足够。

因此本卡把范围收窄为：`finish` 的 `opaque` 乘 alpha 路径，以及同一函数里对 `alpha == 0`/`alpha == 255` 的块级跳过。解预乘（`a` 在 1..=254）与圆角 SDF 保持标量。

## 二、核心设计与规范要求

1. **依赖接入**
   - 用 `cargo add fearless_simd@1.3.0 -p web0_icon` 加到 `crate/tool/icon/Cargo.toml`；根 `Cargo.toml` 没有 `[workspace.dependencies]`，不要新增，也不要手改清单。
   - `fearless_simd 1.3.0` 已在 `Cargo.lock`（经 `ihash 0.2.5` ← `nt_syntax` 进入依赖图），本地 registry 已有 crate；其 `rust-version` 为 1.89，当前 nightly 为 1.102。
   - 内核写成 `#[inline(always)] fn kernel<S: Simd>(simd: S, ...)`，入口用 `dispatch!(Level::new(), simd => kernel(simd, ...))`；不写 `unsafe`、不写平台 intrinsics。

2. **`finish` 的精确整数内核**
   - 按 8 或 16 像素分块读 `alpha`，用 `simd_eq` 得到 `a == 0`、`a == 255` 掩码。`a == 255` 的像素在预乘表示下已经是 straight，直接保留；`a == 0` 的像素三通道清零。
   - `opaque` 模式的 `channel * a / 255` 用 `u16x8` 精确式：`t = c * a; (t + 128 + ((t + 128) >> 8)) >> 8`，对 `c,a ∈ 0..=255` 与整数四舍五入逐值一致；批量写回后再把 alpha 置 255。
   - 不使用 `255.0 / a` 的 f32 倒数，不改变任何现有舍入；不把圆角 `sqrt` 改成向量近似。
   - 尾部不足一块的像素走标量；任意宽度（1、3、7、15、17）必须与标量逐字节一致。

3. **明确不做**
   - 不给 `template`、`dib`、`bmp`、`png_rgb` 加 SIMD；这些路径的像素数或写带宽使收益低于分派与尾部处理成本。
   - 不改 `over`/`fit`；交集矩形、整行 `copy_from_slice` 与并行渲染由 2104 处理。
   - 不引入运行时 CPU 检测分支到每像素；分派只在每次 `finish` 调用一次。

## 三、测试

- `crate/tool/icon/tests/icon.rs` 增加 `finish` 的标量参考与 `fearless_simd` 一致性测试：全透明、全不透明、半透明边缘、圆角、`opaque` 开/关，宽度 1、3、7、15、17、1024。
- 同一测试分别用 `Level::fallback()` 与 `Level::new()` 运行，输出逐字节相等（本卡的整数内核应精确一致，不设 1 LSB 容差）。
- 可选微基准：1024×1024 的 `opaque` 收尾，记录标量与 SIMD 吞吐；基准只作参考，不作为验收门槛。

## 四、相对参考路径

- `crate/tool/icon/src/svg.rs`（`finish`、`Look::is_opaque`）
- `crate/tool/icon/Cargo.toml`
- `crate/tool/icon/tests/icon.rs`
- `issue/todo/2010_icon_parallel_render_and_cdp_fast_diff.md`（同一函数的行切片改造）

## 五、验收标准与执行命令

- `finish` 的 `opaque` 乘 alpha 路径由 `fearless_simd::dispatch!` 分派，零新增 `unsafe`。
- `Level::new()` 与 `Level::fallback()` 下所有像素输出逐字节一致。
- `cargo test -p web0_icon` 与 `./sh/clippy.sh` 全绿。

### 甄别记录（2026-12-13）

- **核实**：`fearless_simd 1.3.0` 已在 `Cargo.lock`，依赖链是 `nt_syntax -> ihash 0.2.5 -> fearless_simd`；本地 registry 同时有 `.crate` 与 index 缓存，可离线加入。其 `edition = "2024"`、`rust-version = "1.89"`，当前工具链 nightly 1.102 满足。
- **核实**：根 `Cargo.toml` 没有 `[workspace.dependencies]`，只有 `[workspace]`、`[workspace.package]` 与 profile；按仓库规范应 `cargo add` 到具体 crate，原卡“在根 Cargo.toml 声明”不成立。
- **核实**：`template` 的 `TRAY_SIDE = 22`，2x 为 44；`dib` 只用于 16/32 的托盘帧；`bmp` 只用于 164×314 与 55×58 的安装器横幅；`png_rgb` 用于 1024 但为 4→3 字节压缩。原卡把这些列为 SIMD 热点不成立。
- **核实**：`finish` 的解预乘除以可变 `a`，`fit` 的 `over` 除以可变 `out_a`；整数 SIMD 没有可变除数，f32 倒数会产生 1 LSB 差异，与测试要求的逐字节一致冲突。原卡的 `f32x4`/`f32x8` 方案不可用。
- **收益判断**：1024² 的 `opaque` 收尾是一次约 4MB 的读改写，标量除法是主要成本；整数 SIMD 可望有 2–3 倍局部提升，但绝对时间在毫秒级，且图标生成本身是构建期工具。圆角 SDF 与半透明解预乘的 SIMD 收益接近零。
- **分类 A（条件性）**：cargo 可测，不需要重编引擎；但同一函数会被 2010 改行切片，必须先合 2010 或由 2010 一并完成，否则同文件冲突。原卡依赖的 2104 已从范围中移除。
- **修订**：删除根 `Cargo.toml`/`[workspace.dependencies]`、`f32` 倒数、`sqrt` 向量化、`template`/`dib`/`bmp`/`png_rgb` 与 `over`/`fit` 条目；行号引用改为符号名；范围收窄到 `finish` 的 `opaque` 路径。
- **建议**：本卡收益偏低。若排期紧张，建议降级为“只做 `finish` 的 `opaque` 内核”，或整卡删除；不值得为构建期图标引入第二套逐像素实现与双 Level 测试。
