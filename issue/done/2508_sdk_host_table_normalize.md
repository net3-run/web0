# 2508 SDK 宿主表归一化，删除不可达兜底

目标包: web0_plugin
目标文件: ./crate/sdk/plugin/src/env.rs, ./crate/sdk/plugin/src/function.rs, ./crate/sdk/plugin/src/buffer.rs, ./crate/sdk/plugin/src/handle.rs, ./crate/sdk/plugin/src/task.rs, ./crate/sdk/plugin/src/entry.rs, ./crate/sdk/plugin/src/host/mod.rs, ./crate/sdk/plugin/src/host/ui.rs, ./crate/sdk/plugin/src/host/keep_alive.rs, ./crate/dev/plugin_example/src/lib.rs
前置依赖: 1806, 1808

## 一、闭环目标

`entry::main` 启动时已经一次性校验宿主表的全部函数入口非空，此后每次 SDK 到宿主的调用仍走 `let Some(f) = host.x else { return Err(...) }`：全 crate 约 65 处这样的守卫，绝大多数在不可能触发的路径上，各自挂着一段永不执行的 `format!` 错误文案，取表加判空在 24 处调用点重复执行。这撞「严禁防御式编程」的红线。`call_run` 与 `emit_run` 另有约 30 行逐行雷同的前置序列。

## 二、核心设计与规范要求

1. `set_host` 在校验之后把宿主表归一化成一个非可选的 `HostFns`：48 个裸 `unsafe extern "C"` 函数指针（C 表 51 个字段扣除 `abi_version`、`struct_size`，再扣 `buf_live_alive`——它由宿主校验但 SDK 从不调用）。存进进程级静态，`Env::host()` 返回它的静态引用。
2. 删掉全部 `let Some(..) else` 守卫与其错误文案。真正可空的 ABI 字段保留，例如传给 ABI 的可选唤醒函数。
3. 测试专用的 `swap_host` 重建归一化表；校验失败时清空静态，所有入口 fail-closed 返回参数错误，与现语义一致。
4. `function.rs`：`call_run` 与 `emit_run` 抽一个 `with_call_env` 帮手，含 guard、frame、arena、实参取出与错误到状态码的映射，两个 run 各剩一个取 payload 的薄壳。
5. `crate/dev/plugin_example` 的 `thread_word` 每次入口调用都 `format!` 线程 id 再哈希，被 `plugin_host_test` 的热循环驱动。线程 id 在线程生命周期内不变，改 `thread_local!` 缓存。

## 三、测试

- `cargo test -p web0_plugin -p web0_plugin_test_host`、`./test.sh`、`./sh/clippy.sh` 全过；`plugin_test_host` 的探针计数用例不变。

## 四、相对参考路径

- ./crate/sdk/plugin/src/env.rs:38
- ./crate/sdk/plugin/src/env.rs:179
- ./crate/sdk/plugin/src/entry.rs:419
- ./crate/sdk/plugin/src/function.rs:440
- ./crate/dev/plugin_example/src/lib.rs:42

## 五、验收标准与执行命令

- 上述测试与 clippy 全过。
- 保留下来的 `let Some` 守卫逐条列进实现记录，每条写明为什么真的可空。

### 实现记录（2026-12-17）

#### 改法摘要

- **`HostFns`**（`env.rs:37`）：48 个裸 `unsafe extern "C"` 函数指针字段，`pub(crate)` 字段直接曝光，无 `Clone`/`Copy` derive（取表走引用，字段本身是 `Copy` 的函数指针，结构体从无按值复制）。算术：C 表 51 字段 − `abi_version` − `struct_size` = 49 个 ABI 函数入口；`buf_live_alive` 是 `host_check` 校验必需、SDK 从不调用（`Live::is_alive` 直读 `BufLive.alive` 原子），不进归一化表，归一化 48 个。
- **存放**：进程级静态 `static FNS: AtomicPtr<HostFns>`（`env.rs:32`），装的是 `Box::into_raw` 的副本，生命同宿主表；原表指针留在 `static HOST` 供 `swap_host` 交还。
- **`HostFns::normalized(host: &sys::Host) -> Option<Self>`**（`env.rs:93`）：校验与提取合在一函数——先 `sys::host_check`（ABI 与全入口），再 48 个逐字段 `?`，缺项按构造答同一个 `None`；校验与提取没有可分的调用点，panic 路径按构造消失，原 `unsafe fn of` 的 48 个 `unwrap` 版删除。审查建议的 `.ok_or(())?` 在 `Option` 返回函数上是 E0277（`Result` 的 residual 不进 `Option`，编译器建议放弃错误信息），故用直接的 Option `?`，语义同为 48 个 `?` 映射到同一个 `None`。`set_host`（`env.rs:167`）与 `swap_host`（`env.rs:201`）各自 `host.as_ref().and_then(HostFns::normalized)` 后自行 `Box::into_raw`；`host_table`（`env.rs:214`）。`set_host` 先归一化再 CAS，落选者释放副本，FNS 在 CAS 成功后 Release 写入；`swap_host` 重建归一化表，校验失败清空 FNS，此后所有入口 fail-closed（见下）——与现语义一致。`swap_host` 无调用者，按卡保留签名。旧表副本随宿主表同寿命，故意不回收（`'static` 契约）。
- **`host_table()`** 改答 `Option<&'static HostFns>`；`Env::host()` 返回其静态引用，`Env::from_raw` 签名随之变化。`entry::main` 仍自跑 `sys::host_check` 以区分 `ERR_ABI`/`ERR_ARG` 返回码，`set_host` 内部再校验一次（一次性启动开销）。顺手项：局部 `fns` 均改名 `table`（env.rs 四处；entry.rs 的 `host_fns` 同规则一并改）。
- **删除守卫 50 处**（一处 = 一个表项的不可达检查；`add_fn`/`add_obj` 的元组守卫计一处、覆盖两个入口）：env.rs 25（21 个 `let Some` + `new_object`/`new_array` 的 None 臂 + `live` 的两个 `?`）、function.rs 7（`value_call`、`channel_new`、channel_emit/call/drop 三处 `and_then` 的入口判空、call_run/emit_run 的表守卫两处并入帮手）、entry.rs 3（`fast_env_of?` 一处，register 的 `add_fn`/`add_obj` 元组守卫一处、`add_method` 一处；`host.as_ref()` 守卫是改写为 `host.is_null()` 的边界校验，不计删除）、buffer.rs 2（`buf_abort`、`buf_unpin`）、handle.rs 1（`drop?`）、task.rs 1（`spawn_blocking`）、host/mod.rs 4（`window_cap`、`caller_get`、`call_take?`、`call_cancel`）、host/window.rs 1、host/event.rs 2、host/ui.rs 2、host/keep_alive.rs 2。diff 层面：38 行 `let Some` 删改（内含迁移进 `with_call_env` 的 3 行与 register 改写为 `is_null` 的 1 行）、元组守卫 1 行、5 处 `?`、13 行 `and_then`（7 行与 let-else 同行）。`register`（`entry.rs:419`）不改签名（plugin_derive 生成的 `__web0_register` 依赖它），改为从归一化静态取 `add_fn`/`add_obj`/`add_method`，原表指针仅透传给宿主调用。
- **`with_call_env`**（`function.rs:440`）：表守卫（`host_table()?`）、`Env::from_raw`、`enter_call`、`arena::enter`、缺参错误（`the call went over already`）、`invoke` + `convert` 全在内，泛型 `<A: CallArgs, R: FromJs>`，返回 `Option<Result<R, JsError>>`。`call_run`（`function.rs:471`）剩取 state、`args.take()`、存结果、取 waker、wake 的薄壳；`emit_run`（`function.rs:619`）剩取 block、`args.take()`、状态码匹配（OK/THROW/ERR_ARG）的薄壳。语义差异一处：emit 的 `value_call` 非异常拒绝状态码原样透传，现统一映射 `ERR_ARG`（THROW 仍 pending→THROW）。embed 宿主确实会答其它状态（`embed/plugin/env_channel.cc:32,40,45,57,66` 的 `ERR_ARG`、`:71,90` 的 `ERR_STATE`），归一不可观察的真正原因是两个宿主都丢弃 run 的返回状态：`embed/plugin/callback.cc:34` 的 `entry->run.Run(*entry, *task);` 不接收返回值，`crate/sdk/plugin_test_host/src/channel.rs:191` 同。
- **`thread_word`**（`plugin_example/src/lib.rs:42`）：FNV 挪进 `thread_local! { static THREAD_WORD }` 初始化器，线程内散列一次；`thread_word()` 只剩 `THREAD_WORD.with(|w| *w)`。

#### 保留下来的可空项与守卫（逐条）

静态表缺失（`host_table()` 为 `None`）是真实可达状态：`set_host` 落败、或 `swap_host` 换入未通过校验的表清空静态之后，一切入口按卡 fail-closed。

- `env.rs:218` 静态指针判空：上述可达状态本体。
- `entry.rs:74` `entry::run`→`ERR_ARG`、`entry.rs:247` `fast_env()?`、`entry.rs:428` `register`→`ERR_ARG`、`async_.rs:187` `poll`→`ERR_ARG`、`function.rs:450` `with_call_env`→`None`→两 run 的 `ERR_ARG`：无表时的 ABI 入口 fail-closed。
- `function.rs:158` `ChannelId::drop`、`buffer.rs:608` `PinnedBuf::drop`、`host/mod.rs:544` `Call::drop`、`host/ui.rs:232` `RunOnUi::drop`、`host/keep_alive.rs:53` `KeepAliveGuard::drop`、`buffer.rs:480` `abort_buf`：析构路径静默跳过——drop 不得 panic，静态被清空的测试场景下把释放留给上下文关闭。
- `function.rs:236` `emit`、`function.rs:560` `ChannelCall::poll`、`host/mod.rs:404` `capabilities`、`host/mod.rs:555` `caller_raw`、`host/mod.rs:578` `take_call`、`host/window.rs:471` `Op::start`、`host/event.rs:97/135` `subscribe`/`unsubscribe`、`host/ui.rs:126` `run_on_ui` 的 poll、`host/keep_alive.rs:38` `KeepAliveGuard::add`、`task.rs:224` `spawn`：无表时按原错误（`HostError::abi`/`state`/文案）拒绝。
- 真可空的其它项：`call_env()`（`handle.rs:412`、`task.rs:221`、`host/mod.rs:577`、`env.rs` 析构过滤）——句柄在调用外 drop、future 在调用外 poll，是设计内的 `None`；`ArgLi::get`/`borrow_at` 的 `slot_at`（`env.rs`）——实参越界是页面的正常输入；`entry.rs:238` `throw_fast` 的 `fast_env()==None`——无上下文的 isolate 无 env 可抛；`entry.rs` `fast_text`/`run`/`register` 的指针判空——ABI 传参校验；`sys::Waker.wake: Option`（`function.rs` 的 `NO_WAKER` 常量、`ui.rs:421` `wake::abi`）与 `async_.rs` `HostWaker.wake`——首次 poll 前未武装的可选唤醒函数，卡面点名保留；各 Desc 的 `run`/`drop`/`cb` 字段填 `Some(...)`，无守卫。

#### 性能证据（临时基准 `tests/bench_host_table.rs`，量完已删）

负载与门禁同一测试宿主，`cargo test --test bench_host_table -- --ignored --nocapture`，改前/改后交错各测 3+ 轮（机器重载，取带宽）：

- 普通入口调用 `add(1,2)` 经 `entry::run`：改前 240–336 ns，改后 240–336 ns，噪声带内不变（该路径本就只取一次表）。
- 一次窗口 `Call<()>` 往返（`focus` 首拍 + 完成回调 + 次拍 `call_take`）：改前 3.0–6.0 µs，改后 3.0–9.8 µs，同带内波动；耗时被测试宿主的全局锁与线性扫描主导。
- `write_many`（一次入口内 10 000 次 `env.set`）：改前 2.6–6.2 ms，改后 3.6–6.0 ms，交错测量重叠——被删的判空是可预测分支，逐调用差值低于本机噪声。
- `thread_word`：改前 2.2–4.2 µs/次（`format!` + `thread::current()` + FNV），改后 22–65 ns/次（TLS 读），约 100×；这是 `plugin_host_test` 热循环的实际收益。
- 结论：归一化的运行时收益在 `thread_word` 与删掉的不可达文案/分支（体积与路径），逐宿主调用的纳秒差在本机噪声之下，无回归。

#### 门禁与备注

- `cargo nextest run -p web0_plugin -p web0_plugin_test_host -p web0_plugin_tray -p web0_app_sysinfo`：176/176 过（探针计数用例未动）。
- `./test.sh`：341/341 过（首跑 `web0_cdp` 一例因 `Can't assign requested address` 端口绑定瞬时失败，`--no-fail-fast` 复跑全绿，与本卡无关）。
- `./sh/clippy.sh`、`cargo +nightly fmt --check`：过；剩余警告 4 条 `static-plugin` unexpected-cfgs（来自 `plugin_derive` 的进行中改动）与 1 条 `crate/tool/icon/src/svg.rs` too-many-arguments，均不在本卡文件。
- `bun tool/issuePlanCheck.js`、`issueRefCheck.js`、`featureMatrixCheck.js`：0 错误。
- 未动：`embed/**`、`engine/**`、`plugin_derive/**`、`plugin_example/Cargo.toml`、`template/**`、`README.mdt` 与中文 README（工作树里它们的改动属他人进行中工作）。
