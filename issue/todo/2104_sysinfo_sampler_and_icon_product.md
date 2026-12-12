# 2104 sysinfo 采样器去阻塞休眠与 Top-K 优化、icon product 裁剪区与多核并行

目标包: `app/sysinfo`, `crate/tool/icon`
目标文件: `app/sysinfo/src/sampler.rs`, `crate/tool/icon/src/product.rs`
前置依赖: 1807, 2008, 2010

## 一、闭环目标

清除 `app/sysinfo` 采样器与 `crate/tool/icon` 产品图生成器中的隐藏阻塞休眠、全量无用堆分配与串行像素循环：

1. **`Sampler::sample()` 内部阻塞 `thread::sleep`**（`app/sysinfo/src/sampler.rs:224-229`）：当两次采样间隔小于 `MIN_PERIOD`（200ms）时，`sample()` 在持有采样器互斥锁期间直接调用 `thread::sleep(MIN_PERIOD - elapsed)`，阻塞调用线程及其他等待采样器的任务。
2. **全量进程表构造 + $O(N \log N)$ 排序后再截断**（`sampler.rs:243-256`）：对系统全部 1,000+ 进程逐一分配 `name`/`status` 堆 `String`、整表排序，随后 `truncate(PROC_MAX)`（400）丢弃大部分结果。
3. **进程筛选逐项堆分配 PID 字符串与重复小写转换**（`sampler.rs:338-357`）：`proc_li()` 每次过滤都对每个进程执行 `proc.pid.to_string().contains(&text)` 分配堆 `String`；按名称排序时在比较器内重复执行 `chars().flat_map(char::to_lowercase)` $O(N \log N)$ 次。
4. **`icon/src/product.rs` 全画布无效扫描与串行多规格渲染**（`product.rs:164-183, 229-238, 293-304, 335-342`）：`fit()` 遍历输出画布全部像素（如 `xxxhdpi` 为 `1920×3200 = 614 万` 像素）并逐像素做边界判断；`phone()`（5 密度）、`tray()`（5 文件）与 `installer()`（DMG + 2 套 Win 横幅）全部在单线程顺序渲染编码。

## 二、核心设计与规范要求

1. **`app/sysinfo/src/sampler.rs` 零阻塞休眠、$O(N)$ Top-K 与零分配过滤**
   - 删除 `Sampler::sample()` 内的 `thread::sleep`；由 `2008` 单调度器保证两次采集间隔不低于 `MIN_PERIOD`，若单次直调落在 `MIN_PERIOD` 内则直接复用上一次缓存快照或按非阻塞路径返回，严禁在持锁同步方法内休眠。
   - 进程采集先收集轻量 `(&Process, u64)` 元组，使用 `select_nth_unstable_by_key(PROC_MAX, ...)` 在 $O(N)$ 时间内选出内存占用前 `PROC_MAX`（400）个进程，仅对入选的 400 个进程分配 `Proc` 结构体与字符串后再排序。
   - `proc_li()` 使用 10 字节栈上十进制格式化（或当 `text` 为纯 ASCII 数字时直接子串匹配栈缓冲）替代 `proc.pid.to_string()`；`ci_contains` 与 `ProcSort::Name` 对纯 ASCII 走 `eq_ignore_ascii_case` / `to_ascii_lowercase` 快路径。
2. **`crate/tool/icon/src/product.rs` 交集矩形合成与 `std::thread::scope` 并行**
   - `fit()` 先计算画布与 `art` 的有效交集矩形 `[x0..x1, y0..y1]`，仅对交集区域按行切片混合，彻底跳过背景空白像素与循环内边界判断。
   - `phone()`、`tray()` 与 `installer()` 使用标准库 `std::thread::scope` 并行执行各尺寸光栅化与 PNG/BMP/ICO 编码（零新增依赖），复用 `2010` 的无额外依赖并发风格。

## 三、测试

- `app/sysinfo/tests/sampler.rs` 补充：连续两次调用 `sample()` 不阻塞休眠；超过 400 个模拟进程时 Top-K 结果与原全量排序完全一致；PID/名称过滤与排序结果一致。
- `crate/tool/icon/tests/icon.rs` 验证 `fit()`、`phone()`、`tray()`、`installer()` 输出像素与原实现逐字节一致。

## 四、相对参考路径

- `app/sysinfo/src/sampler.rs`
- `crate/tool/icon/src/product.rs`

## 五、验收标准与执行命令

- `app/sysinfo/src/sampler.rs` 中不存在 `thread::sleep` 与 `proc.pid.to_string()`。
- `crate/tool/icon/src/product.rs` 中 `fit()` 仅遍历交集区域，多规格输出使用 `std::thread::scope` 并行生成。
- 执行 `cargo test -p web0_sysinfo -p web0_icon` 与 `./sh/clippy.sh` 全部通过。
