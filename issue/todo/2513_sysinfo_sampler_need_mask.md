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

- ./app/sysinfo/src/sampler.rs:257
- ./app/sysinfo/src/bind.rs:599
- ./app/sysinfo/src/bind.rs:631
- ./app/sysinfo/src/bind.rs:746

## 五、验收标准与执行命令

- `cargo test -p web0_app_sysinfo`、`./test.sh`、`./sh/clippy.sh` 全过。
- `watch("cpu", 200)` 五秒的进程 CPU 时间相对改前的下降写进实现记录。
