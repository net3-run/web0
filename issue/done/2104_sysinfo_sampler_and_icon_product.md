# 2104 sysinfo 采样器去阻塞休眠与 Top-K 优化、icon product 裁剪区与多核并行

目标包: `app/sysinfo`, `crate/tool/icon`
目标文件: `app/sysinfo/src/sampler.rs`, `crate/tool/icon/src/product.rs`
前置依赖: 2008, 2010

## 一、闭环目标

清掉 `web0_app_sysinfo` 采样器与 `web0_icon` 产品图生成器的隐藏阻塞、全量无用分配与串行像素循环：

1. `Sampler::sample()` 在两次采样间隔小于 `MIN_PERIOD` 时，持有采样器锁直接 `thread::sleep(MIN_PERIOD - elapsed)`，阻塞调用线程与等待采样器的任务。
2. 进程采集对 `system.processes()` 全部进程构造 `Proc`（`name`/`status` 堆 `String`），整表 `sort_by_key(Reverse(memory))` 后 `truncate(PROC_MAX = 400)`。
3. `proc_li()` 每个进程 `proc.pid.to_string()`；`ProcSort::Name` 在比较器里重复 `chars().flat_map(char::to_lowercase)`。
4. `product.rs` 的 `fit()` 遍历整个输出画布（`xxxhdpi` 1920×3200 = 614 万像素）逐像素判边界；`phone()`/`tray()`/`installer()` 单线程顺序渲染编码。

## 二、核心设计与规范要求

1. **`sampler.rs` 零阻塞休眠、O(N) Top-K、零分配过滤**
   - `Sampler::sample()` 删除 `thread::sleep`：间隔不足 `MIN_PERIOD` 时直接返回上一次缓存快照（或非阻塞返回零速率），由 2008 的单调度器保证间隔；严禁在持锁同步方法内休眠。
   - 先收集轻量 `(&Process, u64)`，用 `select_nth_unstable_by_key(PROC_MAX, ...)` 在 O(N) 选出内存前 `PROC_MAX`，只对入选的 400 个构造 `Proc` 与字符串，再排序。
   - `proc_li()` 用 10 字节栈十进制格式化 PID（`itoa` 或手写栈缓冲）；`ci_contains` 与 `ProcSort::Name` 对纯 ASCII 走 `eq_ignore_ascii_case`/`to_ascii_lowercase`，非 ASCII 才走 `char::to_lowercase`。
2. **`product.rs` 交集矩形与 `std::thread::scope`**
   - `fit()` 先算画布与 `art` 的有效交集 `[x0..x1, y0..y1]`，只对交集按行切片混合，跳过背景空白与循环内边界判断。
   - `phone()`、`tray()`、`installer()` 用 `std::thread::scope` 并行各尺寸光栅化与 PNG/BMP/ICO 编码，零新增依赖；输出顺序与内容确定。像素级 SIMD 不在本卡（2201 只改 `svg.rs` 的 `finish`，不改 `product.rs`）。

## 三、测试

- `app/sysinfo/tests/sampler.rs`：连续两次 `sample()` 不休眠；>400 个模拟进程时 Top-K 与原全量排序一致；PID/名称过滤与排序一致。
- `crate/tool/icon/tests/icon.rs`：`fit()`/`phone()`/`tray()`/`installer()` 输出与原实现逐字节一致。

## 四、相对参考路径

- `app/sysinfo/src/sampler.rs`
- `app/sysinfo/tests/sampler.rs`
- `crate/tool/icon/src/product.rs`
- `crate/tool/icon/tests/icon.rs`
- `issue/todo/2201_fearless_simd_icon_pixel_pipeline.md`

## 五、验收标准与执行命令

- `app/sysinfo/src/sampler.rs` 无 `thread::sleep`，无 `proc.pid.to_string()`；`sample()` 只对入选的 `PROC_MAX` 个进程分配 `Proc`。
- `crate/tool/icon/src/product.rs` 的 `fit()` 只遍历交集区域，多规格输出用 `std::thread::scope`。
- 执行 `cargo test -p web0_app_sysinfo -p web0_icon`、`./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`cargo test -p web0_app_sysinfo -p web0_icon` 可验）。

- 前提核对：`Sampler::sample` 仍有 `if elapsed < MIN_PERIOD { thread::sleep(MIN_PERIOD - elapsed) }`；`system.processes().values().map(|proc| Proc { name: ..., status: ... }).collect()` 后 `sort_by_key(Reverse(memory))` + `truncate(PROC_MAX)`；`proc_li` 仍 `proc.pid.to_string().contains(&text)`，`ProcSort::Name` 仍 `chars().flat_map(char::to_lowercase)`。`product.rs` 的 `fit` 仍 `enumerate_pixels_mut` 全画布，`phone`/`tray`/`installer` 仍单线程。
- 已修：行号（`sampler.rs:224-229/243-256/338-357`、`product.rs:164-183/229-238/293-304/335-342`）改为 `Sampler::sample`/`proc_li`/`ProcSort::Name`/`fit`/`phone`/`tray`/`installer` 符号；补“SIMD 归 2201”，避免与 P22 改同一像素循环；crate 名改为 `web0_app_sysinfo`。
- 排序：2008（单调度线程）→ 本卡；2010（并行渲染与短路）→ 本卡；1807 只把 `WATCH_LI` 改哈希表，先 1807 再做本卡；2201 只改 `svg.rs` 的 `finish`，不改 `product.rs`，本卡的交集裁剪独立。
- 结论：保留，A 类。
- **审查补记（2026-12-13，审查回灌定案）**：实现形态两处与卡面字面不符，按目标裁定成立。一、间隔内阻塞的真实形态是 2008 之后的 `Condvar::wait_until` 持锁等待（非字面 `thread::sleep`），阻塞语义相同，按「非阻塞返回缓存快照」处理。二、「Top-K 与全量排序一致」需输入序号决胜键才在并列处精确成立（sysinfo 返回序逐次不同），已实现并测试固化；测试数据 `% 37` 使并列横跨切割点（形状断言 `above < PROC_MAX < above + equal`）。缓存改 `Arc<Sample>` 句柄后，间隔命中与真实读路径零深拷贝，`bind.rs` 机械适配 7 行（+3/−4，同一热路径）。金标 32 文件逐字节一致为一次性验证（原实现已删），仓库内以朴素参考 `fit` 对拍（6 帧：正/零/奇数偏移、双向溢出、带底色）与并行渲染确定性测试固化；金标生成 29.5s→15.6s。确定性测试用注入 `period`（1 小时）替代 wall-clock 断言，负载下稳定。
