# 1202 体积、启动与调用开销基准台

目标包: script
目标文件: ./script/benchCollect.js, ./issue/bench_summary.md
前置依赖: 0307, 0704, 0803, 0903, 1004, 1104

## 一、闭环目标

五个平台同一套采集脚本 `script/benchCollect.js`，实测产物体积、冷启动、插件调用开销、JS 得分与常驻内存，结果汇总进 `./issue/bench_summary.md`，作为裁剪与升级的对照数据。

## 二、核心设计与规范要求

1. 测量维度固定五项：
   - 产物体积：裸体积与 zstd 压缩后体积，可执行文件加随包资源合计。
   - 冷启动：进程启动到首帧。客户端在首帧回调打点输出到标准输出，脚本从进程启动计时。
   - 插件调用开销：同步慢路径、同步快速调用（0307）、异步（0306）、缓冲入参与出参（0305）四类，各 10 万次，取 p50/p99。
   - JS 得分：Speedometer / JetStream 子集，按 `jit` 关（纯 Ignition）、`jit-baseline`（只留 Sparkplug）、`jit` 开（Sparkplug + Maglev + TurboFan）三档；iOS 只参与 `jit` 关档。
   - 常驻内存：RSS。
2. 采集脚本一套跑全平台：macOS、Linux（x86_64 与 arm64）、Windows（x64 与 arm64）、Android（1004）、iOS（1104）；输入是 0803、0903、1004、1104 产出的 `blink_client` 与各基线文件。
3. 文档引用按 `./skill/bench.md`：表格、图与数字的写法照办，引用必须指向 `./issue/bench_summary.md` 的数据行。
4. 数据必须真实采集：来自本机或测试机的真实跑测日志，脚本同时输出原始数据文件与汇总表，严禁估算或捏造。
5. 体积维度多一档代码生成：默认 `-O2` 与 `opt-size` 的 `-Os`（0401 定义）；起点是 0201 在 macOS 上首次实测的最小组合数字。

## 三、测试

- 执行一次全套自动采集命令，验证生成的数据文件格式合法且无缺失字段。
- 同一环境重复采集一次，冷启动与调用开销的 p50 波动记录在案，作为后续对比的噪声区间。

## 四、相对参考路径

- `./skill/bench.md`
- `./issue/bench_summary.md`

## 五、验收标准与执行命令

- `bun script/benchCollect.js` 产出全 5 平台的真实采集数据表；`./issue/bench_summary.md` 汇总入库。
