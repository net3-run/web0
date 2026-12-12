# 2202 用 fearless_simd 加速 CDP 截图差异比对（arena 保留标量）

目标包: `crate/dev/cdp`
目标文件: `crate/dev/cdp/Cargo.toml`, `crate/dev/cdp/src/compare.rs`, `crate/dev/cdp/tests/cdp.rs`
前置依赖: 2010

## 一、闭环目标

`crate/dev/cdp/src/compare.rs` 的 `compare` 在尺寸一致时逐像素取 `&golden[at*4..at*4+4]` 与 `&shot[at*4..at*4+4]` 比较；4K 截图（`2560×1600`，约 410 万像素、16.4MB）在存在差异时要走完整趟。把这块比较改成 16/32 字节的块比较，可以在“大部分像素相同、少量差异”的回归场景下快速跳过相等块。

`crate/sdk/plugin/src/arena.rs` 不在本卡范围：`entry.rs` 的 `fast_text` 已经先用 `bytes.is_ascii()` 判断，纯 ASCII 直接借用原始字节并返回 `&str`，根本不进入 `retain_latin1`；只有含 `>= 0x80` 的字符串才会走两趟转码，且这类字符串通常很短。原卡的“每次 Fast API 都两趟标量”“纯 ASCII 快路径”与现状不符。

## 二、核心设计与规范要求

1. **依赖接入**
   - 用 `cargo add fearless_simd@1.3.0 -p web0_cdp` 加到 `crate/dev/cdp/Cargo.toml`；根 `Cargo.toml` 没有 `[workspace.dependencies]`，不要新增或手改。
   - `fearless_simd 1.3.0` 已在 `Cargo.lock`（经 `ihash <- nt_syntax`），本地 registry 有缓存；`rust-version = 1.89`，当前 nightly 1.102 满足。
   - 内核写成泛型 `fn kernel<S: Simd>(simd: S, ...)`，`dispatch!` 每次 `compare` 调用分派一次；零新增 `unsafe`。

2. **块比较与稀疏标红**
   - 以 `u32x4`（16B，4 像素）或 `u32x8`（32B，8 像素）读取 `golden` 与 `shot` 的原始 RGBA；`simd_eq` 得到一个 lane 对应一个像素的掩码。
   - 相等块直接跳过，不分配 `marked`、不写任何字节。发现首个差异块时才克隆 `shot` 作为 `marked`。
   - 差异块内不要用 `eq.select(shot_v, red_v)` 回写整块：那会把相等像素也写一遍，4K 图上是 16MB 的额外写带宽，对稀疏差异明显慢于标量。正确做法是块级 `any` 判断后，对该块 4/8 个像素做标量比较，只写差异像素的 `RED`，并累加差异数。
   - 尾部不足一块的像素走标量；任意宽度（1、3、5、17）与现有结果逐字节一致。
   - `ratio` 的分母仍是 `width * height`；尺寸不一致仍是 1.0 与整图标红，交给 2010 的 `RgbaImage::from_pixel` 清理。

3. **与 2010 的边界**
   - 2010 负责解码前 `golden == shot` 短路与解码后整块相等短路；本卡只处理“确有差异”时的块比较与标红。
   - 不重复实现 2010 的短路；如果 2010 先落地，本卡在其循环上替换内层比较。

4. **不迁移 arena**
   - `arena.rs` 的 `retain_latin1` 保持标量；`convert.rs`/`entry.rs` 的 ASCII 快路径不动。

## 三、测试

- `crate/dev/cdp/tests/cdp.rs` 与 `compare.rs` 单测：全同图、单像素差异（首/中/尾）、整图差异、非对齐宽度（1、3、5、17）、尺寸不同。
- 每个用例分别用 `Level::fallback()` 与 `Level::new()` 运行，`ratio` 与标红 PNG 逐字节一致；标红只允许差异像素为 `RED`，其余像素保持 `shot` 原值。
- 不新增 `retain_latin1` 的 SIMD 测试；现有 `crate/sdk/plugin` 单测保持通过。

## 四、相对参考路径

- `crate/dev/cdp/src/compare.rs`
- `crate/dev/cdp/Cargo.toml`
- `crate/dev/cdp/tests/cdp.rs`
- `crate/sdk/plugin/src/entry.rs`（`fast_text` 的 ASCII 借用路径）
- `crate/sdk/plugin/src/arena.rs`（`retain_latin1`，保持标量）

## 五、验收标准与执行命令

- `compare` 的像素比较由 `fearless_simd::dispatch!` 分派，零新增 `unsafe`；标红只写差异像素。
- `Level::new()` 与 `Level::fallback()` 下 `ratio` 与 PNG 逐字节一致。
- `arena.rs` 不因本卡改动。
- `cargo test -p web0_cdp` 与 `./sh/clippy.sh` 全绿。

### 甄别记录（2026-12-13）

- **核实**：`compare.rs` 80 行；`compare` 在尺寸相同时逐像素比较，尺寸不同时 `shot.clone()` 后整图覆写为 `RED`；`Diff.ratio` 分母为总像素数。2010 计划加解码前字节短路与解码后整块短路，本卡的 SIMD 只影响“有差异”路径。
- **核实**：`fearless_simd 1.3.0` 已在 `Cargo.lock`（`nt_syntax -> ihash 0.2.5 -> fearless_simd`），本地 registry 有 `.crate` 与 index 缓存；MSRV 1.89，当前 nightly 1.102。根 `Cargo.toml` 无 `[workspace.dependencies]`。
- **核实**：`crate/sdk/plugin/src/entry.rs` 的 `fast_text` 在调用 `retain_latin1` 之前已有 `if bytes.is_ascii() { return Ok(str::from_utf8_unchecked(bytes)) }`；纯 ASCII 字符串不进 arena，也没有两趟扫描。`retain_latin1` 只处理含非 ASCII 字节的短字符串。原卡“绝大多数 JS 字符串纯 ASCII，因此要 SIMD 快路径”的推理与现状相反：快路径已经存在。
- **核实**：当前 `arena.rs` 是 `thread_local! { RETAIN: RefCell<Vec<Box<[u8]>>> }`，每次最外层调用 `clear()`；没有 1803 所说的“复用 bump slab”。原卡引用不存在的设计。
- **修正设计**：原卡用 `eq.select(shot_v, red_v)` 整块回写，会把相等像素也写进 `marked`；4K 图上是 16MB 的额外写。改为块级 `any` 跳过 + 差异块内标量标红，才符合“稀疏差异”的实际场景。
- **收益判断**：块比较本身可从约 4M 次 32 位比较降到 1M 次 128 位比较，局部 2–4 倍；但 2010 的解码前短路已让“完全相同的截图”不进入解码，真正走 SIMD 的只有确有差异的回归，且标红 PNG 编码通常比比较更贵。整体收益中等偏低。
- **分类 A（条件性）**：cargo 可测，不需要重编引擎；与 2010 改同一函数，应先合 2010 或由 2010 一并完成。原依赖 1803/2201 已移除（arena 不做，SIMD 风格无需跨卡依赖）。
- **修订**：删除 arena 全部条目与 1803 依赖；删除“bump slab”“每次 Fast API 两趟标量”等不成立表述；行号引用改为符号名；修正标红写回策略；范围收窄到 `compare.rs`。
- **建议**：本卡可降级为“在 2010 之后按 profile 决定是否做”，不值得单独排期；若做，只做块比较与差异块标红，不碰 arena。
