# 1507 sysinfo 绑定层审查修订

目标包: web0_app_sysinfo
目标文件: ./app/sysinfo/src/bind.rs, ./app/sysinfo/src/sampler.rs, ./app/sysinfo/Cargo.toml, ./app/sysinfo/tests/bind.rs
前置依赖: 1505

## 一、闭环目标

开发会话对 1505（sysinfo 绑定层）的意见在本卡收口：watch 的三个正确性缺陷（锁内采样阻塞 JS 线程、超大周期一次睡到底导致线程泄漏、首轮采样卡 JS 线程）修掉，锁、命名、测试断言等规范项一次清掉。参考应用 `app/sysinfo/web0.nt` 的启动脚本（`start: index.html`）属于 1505 未完成的另一部分，不在本卡。主控在收尾时已补过 `app/sysinfo/tests/bind.rs` 假宿主表的 `fast_env_of: None` 字段（测试桩），与本卡的条目无冲突。

## 二、核心设计与规范要求

除注明外，位置按符号给出，落地时按符号找。

正确性：

1. watch 线程在共享锁内采样，JS 线程被陪绑：`src/bind.rs` 的 `tick`。watch 线程在共享 `Mutex<State>` 锁内（`state()` 取守卫后）执行 `sampler.sample()`，其内 `thread::sleep` 至少 MINIMUM_CPU_UPDATE_INTERVAL（约 200ms，见 sampler.rs），期间 JS 线程的 all()/cpu()/memory()/process_li() 全被阻塞；all() 还在持锁期间调 `OwnedBuf::new`。改法：sampler 单独一把锁，round 换成短临界区交换（`Mutex<Option<Arc<Sample>>>`），缓冲组装移出锁外；watch 拒绝 `ms` 小于 MINIMUM_CPU_UPDATE_INTERVAL 的周期。
2. watch_run 一次睡到底、unwatch 后线程泄漏：`bind.rs` 的 `watch_run` 对超大 `ms` 一次 `thread::sleep(deadline - now)` 睡到 deadline，unwatch 置位 stop 后线程仍在睡，线程、JsChannel 与 Arc 永久滞留。改法：分段 sleep（每段不超过 250ms，醒来查 stop）或 Condvar，退出时释放 channel。
3. 首轮采样在 JS 线程同步执行：`bind.rs` 的 `round_of` 在 state.round 为空时同步调 `sampler.sample()`，首个 getter 卡 JS 线程约 200ms。改法：首轮经 spawn_blocking 预热，或首读接受零速率不睡。

可延后（清理与规范，先修正确性三条）：

4. bind.rs 的两把静态锁（STATE、WATCH_LI）是 `std::sync::Mutex`，换 parking_lot。
5. stop 检查与 emit 之间有窗口，unwatch 后仍可能到达一次在途推送（`tick` 的 send 开头查 stop，良性）：写明契约，或收紧为「unwatch 返回后不再有推送」。
6. 首个 tick 若 sampler_of 失败，线程静默退出、map 条目残留：失败时清表项并经 channel 报错。
7. `shares_of` 英文复数命名改 `_li`。
8. Cargo.toml 的 web0_plugin 同时在 [dependencies] 与 [dev-dependencies]，后者冗余，删。
9. tests/bind.rs 的废话断言：`assert!(!arch.is_empty())` 与上方 match guard 重复，删。

## 三、测试

- 锁改造后：采样进行中并发调 all() 在时限内返回（并发用例）；缓冲组装不在锁内的核对（计时用例加代码审查）。
- watch：unwatch 后线程在限期内退出（分段 sleep 可中断）；`ms` 低于下限时 watch 报错；首个 tick 采样失败时表项被清且报错。
- 首读：预热完成后首个 getter 限时返回，不再睡 200ms。
- `cargo nextest run -p web0_app_sysinfo` 全绿。

## 四、相对参考路径

- ./crate/sdk/plugin/src/host.rs
- ./app/sysinfo/README.mdt
- ./skill/rust.md

## 五、验收标准与执行命令

- `cargo nextest run -p web0_app_sysinfo` 全绿。
- `cargo +nightly fmt -p web0_app_sysinfo -- --check` 与 `cargo +nightly clippy -p web0_app_sysinfo --tests --all-targets --all-features -- -D warnings` 干净。
- `./test.sh` 全绿。

### 甄别记录

- 全部 9 条逐条核实成立：`tick` 在 `state()` 守卫内调 `sampler.sample()`；`watch_run` 一次 `thread::sleep(deadline - now)` 睡到底、stop 只在醒来后查；`round_of` 的首读同步采样。规范项四条（锁、CRLF 无关的命名、Cargo.toml 冗余 dev-dependencies、tests/bind.rs 的重复断言）按子代理结论保留，落地时按符号复核。
- 删除：无。
- 改判：无；三条正确性的位置描述按现行代码改写（tick/watch_run/round_of）。
- 现状备注：主控补的 tests/bind.rs 假宿主表 `fast_env_of: None` 与本卡无关，不构成条目；`app/sysinfo/web0.nt` 的 `start: index.html` 仍属 1505 的未完成部分，本卡不碰。
- 无未核实条目（除第 4-9 条规范项按符号落地时逐个复核）。
