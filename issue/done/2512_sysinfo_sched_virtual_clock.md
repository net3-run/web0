# 2512 sysinfo 调度器虚拟时钟，测试去墙钟

目标包: web0_app_sysinfo
目标文件: ./app/sysinfo/src/bind.rs, ./app/sysinfo/tests/bind.rs
前置依赖: 2008, 2104

## 一、闭环目标

watch 的计时用例靠两个线程在墙钟窗口里都按时干活：调度线程醒来后要全量读一次主机，高负载下读进程表可拖到数百毫秒；推送只是把调用排进测试宿主，测试线程还得驱动一轮才算一次推送。`drive_for` 与 `drive_until` 是 5ms 睡眠轮询加固定窗口，窗口内任一线程被饿一下，「短周期 watch 推了不止一次」的断言就失败，今天在本机高负载下复现过。生产侧的期限锚在 `Instant::now()`，没有可注入的时钟。

## 二、核心设计与规范要求

1. 虚拟时钟：一个进程级的毫秒原子量，0 表示真实模式。`bind.rs` 内用一个 `sched_now()` 统一替换 `sched_run`、`push_round`、`watch_start` 里的 `Instant::now()`。测试接缝两个函数：启用虚拟模式、推进毫秒，推进之后唤醒调度线程。
2. 虚拟模式下推进一个周期，线程醒来按虚拟时刻弹堆，一轮推送内联完成；测试随即驱动测试宿主并断言精确的推送次数与间隔，两秒虚拟时间里最短周期恰好十次推送。等待不再依赖机器负载。
3. 2008 定下的单线程加 Condvar、没有睡眠的原样保持；生产路径的变化只有 `sched_run`、`push_round`、`watch_start` 三处把 `Instant::now()` 换成 `sched_now()`（`SCHED_MS` 为 0 时它就是 `Instant::now()`，外加一次松弛的原子读），其余不碰测试接缝。唯一偏离：`sched_run` 的取时从调度器锁外移进锁内——虚拟模式下线程无界等推进，推进若落在「读时刻 → 加锁弹堆」之间会丢唤醒，线程带着过期时刻入睡，要等下一次推进才醒；锁内取时后推进（同一把锁）与读时刻天然串行。真实模式语义不变：弹堆判据 `due > now` 对锁外读、锁内读结论一致。
4. 同文件收口：`Info` 是构造后不变的数据，取它与推送它却每次锁住整个采样器，改成一次性初始化的静态；`all_buf` 与 `push_of(Kind::All)` 手写同一份字段构建，抽成一个函数；`sampler_of` 刚填好非空就 `ok_or_else` 的不可达兜底删掉。

## 三、测试

- 高负载下（并行跑 cargo 构建）`cargo nextest run -p web0_app_sysinfo` 连跑 100 次 0 失败，每个用例墙钟低于 1 秒。
- 断言全部改成虚拟时间下的精确性质：周期、首批延迟、取消之后不再推送。

## 四、相对参考路径

- ./app/sysinfo/tests/bind.rs:146
- ./app/sysinfo/tests/bind.rs:681
- ./app/sysinfo/src/bind.rs:293
- ./app/sysinfo/src/bind.rs:859
- ./app/sysinfo/src/bind.rs:910
- ./app/sysinfo/src/sampler.rs:164

## 五、验收标准与执行命令

- `cargo nextest run -p web0_app_sysinfo` 连跑 100 次 0 失败。
- `./test.sh`、`./sh/clippy.sh` 全过。
