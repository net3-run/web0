# 2513 sysinfo 采样按需求刷新

目标包: web0_app_sysinfo
目标文件: ./app/sysinfo/src/sampler.rs, ./app/sysinfo/src/bind.rs, ./app/sysinfo/tests/sampler.rs
前置依赖: 2104

## 一、闭环目标

`Sampler::read` 每轮无条件做全部刷新。读进程表是唯一随进程数线性增长的调用，最重进程列表还为前 400 行各建两个堆字符串；磁盘、网络、IOKit 组件同样逐轮全跑。而 `watch("cpu")` 的推送只用三个字段，最小周期 200ms，等于每秒五次全进程表扫描白付。负载高时一轮读拖过周期，直接压低推送节奏。

## 二、核心设计与规范要求

1. `Sample` 的列表字段改 `Arc<Vec<_>>`；`read` 收一个需求位掩码，未刷新的分片从上一轮克隆 `Arc` 携带，零拷贝。
2. `push_round` 取批内各 watch 种类的并集传给刷新：只有 cpu 的批只刷新 CPU 占用与负载均值。getter 路径保持全量读，语义仍是间隔内答上一轮。
3. 速率的分母按分片各记上次刷新的时刻，未刷新的分片不更新速率。

## 三、测试

- `tests/sampler.rs`：掩码传播（只有 cpu 的批不碰进程、磁盘、网络、组件）；同一轮里 cpu 字段与全量读的结果一致。
- 同机对比 `watch("cpu", 200)` 跑 5 秒的进程 CPU 时间与推送间隔抖动。

## 四、相对参考路径

- ./app/sysinfo/src/sampler.rs:338
- ./app/sysinfo/src/bind.rs:690
- ./app/sysinfo/src/bind.rs:711
- ./app/sysinfo/src/bind.rs:875

## 五、验收标准与执行命令

- `cargo nextest run -p web0_app_sysinfo`、`./test.sh`、`./sh/clippy.sh` 全过。
- `watch("cpu", 200)` 五秒的进程 CPU 时间相对改前的下降写进实现记录。

### 实现记录

分片按需求位掩码刷新：`NEED_CPU/MEMORY/DISK/NET/TEMPERATURE/PROC` 六个位，`Kind::need()` 按推送内容取位（memory watch 连带磁盘分片），`push_round` 取批内并集传给 `tick_round`；getter 路径仍按 `NEED_ALL` 要全量，各分片自己的间隔没到就答上一轮。`Sample` 的 `cpu_li`/`disk_li`/`net_li`/`temperature_li`/`proc_li` 是 `Arc<Vec<_>>`，没刷新的分片原样携带上一轮的 `Arc`，零拷贝；每分片各记上次刷新时刻（记在刷新完成时，理由见下），速率只在该分片刷新时按它自己的间隔重算（首轮速率全为零不变），`process_detail` 的速率走进程表分片的间隔。

与二.2 参考写法的两处偏离：

1. 跨度锚定。getter 的跨度不按「`at_li[shard] + period` 取最小」锚定，而是按「轮的交付时刻 + period」。原因：高负载下一次整读可超过 period（实测 1.4s > 200ms），按分片时刻锚定的轮在交付那一刻就已过期，每个 getter 都会整读，形成永久整读的活锁；按交付锚定后，「跨度之内不拿 sampler 锁、跨度之外重读」两条都保住。代价：整读超过 period 时，交付的轮里先刷的分片可能旧于一个 period（改前 getter 答的轮可以无限旧，实际是收紧）。
2. 跨度只由 getter 的读锚定。watch 推出的轮替换 `ROUND` 的内容，但沿用其上还没过完的跨度；`ROUND` 为空（采样器的第一轮，它整轮都刷）才按交付锚一个整跨度。原因：`watch("cpu", 200)` 每 200ms 一跳，若每跳都重新锚定，getter 能重读的窗口只剩一跳里那次 CPU 读的几毫秒，页面常见的 `watch("cpu")` 加每秒轮询 `memory()` 就永远读不到新分片。代价：getter 答的非 watch 分片最多旧「一个 period + 一次读」。watch 路径自己从不走 `round_of()`：需求里没有到期分片时，直接答采样器站着的那一轮（`sampler.standing()`），不读主机、不动跨度——`watch("info")`、`watch("fan_li")`（需求为零）与周期短于采样器 period 的 watch 因此不为别的分片付一分钱。

`watch("cpu", 200)` 跑 5 秒的进程 CPU 时间（临时用例以最短周期推 5 秒，`/usr/bin/time -l` 量测试二进制的 user+sys，各跑 3 次取中位；两组紧挨着做，本机正在全量构建 Chromium，负载 100–133）：

- 改前：user+sys 中位 1.10s（1.05 / 1.10 / 1.15）；5 秒推 7 次，间隔 min/mean/max 571 / 682 / 808 ms。
- 改后：user+sys 中位 0.29s（0.28 / 0.29 / 0.29）；5 秒推 24 次，间隔 min/mean/max 180 / 200 / 216 ms。

进程 CPU 时间降到约三分之一，推送贴回 200ms 周期，间隔不再被整读拖弯。

漏调刷新的用例与变异验证：内存分片由结构性用例 `the_memory_shard_refreshes_when_its_span_is_out` 守住刷新与携带之分——`period` 置零后 `sample_ready(NEED_MEMORY)` 必须把 `refreshed_li` 的内存项推到 2、其余分片停在 1。`refresh_memory()` 调用本身的漏调在这条用例下不会红（计数照样到 2），且本机没有它的确定性断言：macOS 26 上 sysinfo 的 `used = internal − purgeable + wire + compressor` 不含应用匿名页，`available = active+inactive+free+speculative` 在应用分配时四项此消彼长、净变化为零（实测触写 2GB 只有 free 挪进 active/inactive），故内存数值对自造或环境的分配都不响应。人工步骤（同 cpu）：注释 `refresh_memory()` 后读 `memory()` 两次（间隔大于 `MINIMUM_CPU_UPDATE_INTERVAL`），变异下两次 used 位级相同（冻结在 `Sampler::new()` 的基线），还原后数值随机器活动变化。cpu 分片同理没有稳定的数值断言：全量构建把各核顶满（实测两次相隔 250ms 的读 global usage 都是 1.0，无变异也相等），冻结与否区分不开。人工步骤：注释 `refresh_cpu_usage()` 后，在机器有空闲核时读 `cpu()` 两次（间隔大于 `MINIMUM_CPU_UPDATE_INTERVAL`），变异下两次数值位级相同（冻结在 `Sampler::new()` 的基线，本机实测 0.59815556 两次），还原后数值随机器活动变化；两条均已由该人工步骤验证。`refresh_processes` 的漏调由 `the_getters_read_the_host_again_while_a_watch_of_the_cpu_keeps_ticking` 守住：watch cpu 持续跳动的轮带着的旧表里没有测试新起的子进程，跨度外的 `process_detail` 重读后才点得到它，注释 `refresh_processes` 即红；`tick_round` 沿用跨度临时改回每跳重新锚定的变异也以它验证，连跑 3 次全红（轮询 500ms、时限 1.2s，watch 以两倍墙速连跳时每跳的重锚总赶在过期之前）。
