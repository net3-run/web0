# 2508 SDK 宿主表归一化，删除不可达兜底

目标包: web0_plugin
目标文件: ./crate/sdk/plugin/src/env.rs, ./crate/sdk/plugin/src/function.rs, ./crate/sdk/plugin/src/buffer.rs, ./crate/sdk/plugin/src/handle.rs, ./crate/sdk/plugin/src/task.rs, ./crate/sdk/plugin/src/entry.rs, ./crate/sdk/plugin/src/host/mod.rs, ./crate/sdk/plugin/src/host/ui.rs, ./crate/sdk/plugin/src/host/keep_alive.rs, ./crate/dev/plugin_example/src/lib.rs
前置依赖: 1806, 1808

## 一、闭环目标

`entry::main` 启动时已经一次性校验 51 个宿主入口全部非空，此后每次 SDK 到宿主的调用仍走 `let Some(f) = host.x else { return Err(...) }`：全 crate 约 65 处这样的守卫，绝大多数在不可能触发的路径上，各自挂着一段永不执行的 `format!` 错误文案，取表加判空在 24 处调用点重复执行。这撞「严禁防御式编程」的红线。`call_run` 与 `emit_run` 另有约 30 行逐行雷同的前置序列。

## 二、核心设计与规范要求

1. `set_host` 在校验之后把宿主表归一化成一个非可选的 `HostFns`：51 个裸 `unsafe extern "C"` 函数指针，`Copy`。存进进程级静态，`Env::host()` 返回它的静态引用。
2. 删掉全部 `let Some(..) else` 守卫与其错误文案。真正可空的 ABI 字段保留，例如传给 ABI 的可选唤醒函数。
3. 测试专用的 `swap_host` 重建归一化表；校验失败时清空静态，所有入口 fail-closed 返回参数错误，与现语义一致。
4. `function.rs`：`call_run` 与 `emit_run` 抽一个 `with_call_env` 帮手，含 guard、frame、arena、实参取出与错误到状态码的映射，两个 run 各剩一个取 payload 的薄壳。
5. `crate/dev/plugin_example` 的 `thread_word` 每次入口调用都 `format!` 线程 id 再哈希，被 `plugin_host_test` 的热循环驱动。线程 id 在线程生命周期内不变，改 `thread_local!` 缓存。

## 三、测试

- `cargo test -p web0_plugin -p web0_plugin_test_host`、`./test.sh`、`./sh/clippy.sh` 全过；`plugin_test_host` 的探针计数用例不变。

## 四、相对参考路径

- ./crate/sdk/plugin/src/env.rs:69
- ./crate/sdk/plugin/src/entry.rs:475
- ./crate/sdk/plugin/src/function.rs:434
- ./crate/sdk/plugin/src/function.rs:593
- ./crate/dev/plugin_example/src/lib.rs:39

## 五、验收标准与执行命令

- 上述测试与 clippy 全过。
- 保留下来的 `let Some` 守卫逐条列进实现记录，每条写明为什么真的可空。
