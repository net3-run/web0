# 1202 体积、启动与调用开销基准台

目标包: script
目标文件: ./script/benchCollect.js, ./script/lib/benchRun.js, ./script/benchCollect.test.js, ./issue/bench_summary.md
前置依赖: 0307, 0704, 0803, 0903, 1004, 1104

## 一、闭环目标

同一套采集脚本在五个平台量五类数字：产物体积、冷启动、插件调用开销、JS 得分、常驻内存。原始数据落文件，汇总进 `./issue/bench_summary.md`，作为裁剪与升级的对照。缺主机、缺客户端就记「未跑」，不估算、不补数。

## 二、核心设计与规范要求

1. 命令行：`bun script/benchCollect.js --target <名字> --out <目录> [--all | --size | --start | --call | --js | --rss] [--repeat <n>]`，`--target` 覆盖 10 个目标：`mac-arm64`、`mac-x64`、`win-x64`、`win-arm64`、`linux-x64`、`linux-arm64`、`android-arm64`、`android-x64`、`ios-arm64`、`ios-sim`。默认 `--all`，`--repeat` 默认 3。
2. 产物体积：可执行文件、`.app` 或 APK/IPA 加随包资源合计，报裸字节与 `zstd -19` 后字节。量法固定：目录内全部文件求和，压缩用 `zstd -19 -T0`，与 `issue/baseline_mac.md` 同口径。
3. 冷启动：从 `spawn` 到首帧落盘。命令是 `web0 <应用 main.js> --offscreen --screenshot=<临时文件> --size=1280x800`（1502），计时取进程启动到文件出现；去掉 PNG 编码的固定开销就按同机同版本相减，不另加埋点。没有 `offscreen` 的客户端直接报「未跑」，不拿窗口创建时间冒充首帧。
4. 插件调用开销：用 `crate/dev/plugin_example` 与一个临时页面，四类各 10 万次：同步慢路径、同步快速调用（0307）、异步（0306）、缓冲入参与出参（0305）。页面里用 `performance.now()` 包住整段循环，报 p50/p99；`--repeat 3` 取中位数。快速调用不命中的次数一并记下，避免把慢路径数字当快速路径。
5. JS 得分：`engine/src/third_party/speedometer` 与 `engine/src/third_party/jetstream` 经回环 HTTP 静态服务跑；三档分别是 `jit` 关（纯 Ignition）、`jit-baseline`（只留 Sparkplug）、`jit` 开（Sparkplug + Maglev + TurboFan），对应三个客户端构建。iOS 只参与 `jit` 关档。跑分需要 1501 的远程调试或 1502 的离屏，二者未落地时记「未跑」。
6. 常驻内存：首帧后静置 10 秒读 `ps -o rss=`，重复 3 次报中位数；同时记录进程数，单进程应恒为 1，多于 1 直接标失败。
7. 五平台同一脚本：客户端路径、`ps`/`zstd` 的差异收在 `script/lib/benchRun.js` 的纯函数里，入口只做命令行与打印。主机清单按 `./skill/test.md` 的 `rs.test` 路由；没有的主机记「未跑」并写明缺什么。跨平台构建仍由 0803、0903、1004、1104 与 1406 提供，本卡不负责造客户端。
8. 汇总：`issue/bench_summary.md` 一行一个「目标 × 指标 × 构建键」，列体积、冷启动 p50、调用 p50/p99、JS 得分、RSS、采集日期与主机；原始数据写 `issue/bench_raw/<日期>/<target>.nt` 并在表里链过去。文档写法照 `./skill/bench.md` 的图表与数字规范。
9. 数据真实：脚本只接受采集到的文件，字段缺失就少一行；禁止用常量、估算或上一次的数字补齐。

## 三、测试

- `script/benchCollect.test.js`：汇总行格式、缺字段处理、「未跑」原因、体积求和与 zstd 命令构造、`--repeat` 取中位数，全部用夹具文件，不跑真实客户端。
- 同一环境连跑两次，冷启动与调用 p50 的差值写进 `issue/bench_summary.md` 的噪声行，作为后续对比的区间。
- `bun script/benchCollect.js --target mac-arm64 --all --out /tmp/web0-bench` 在本机产出完整的一组文件；没有 1502 时 `--start`、`--js` 记「未跑」而不是失败。

## 四、相对参考路径

- ./skill/bench.md
- ./issue/baseline_mac.md
- ./issue/bench_summary.md
- ./script/build.js
- ./crate/dev/plugin_example/src/lib.rs

## 五、验收标准与执行命令

- `bun test benchCollect`（或 `./test.sh`）全绿。
- `bun script/benchCollect.js --target mac-arm64 --all --out /tmp/web0-bench` 产出 `size.nt`、`start.nt`、`call.nt`、`js.nt`、`rss.nt` 与汇总行；缺的指标写「未跑」与原因。
- 五平台全表是 CI/人工步骤：各主机按 `./skill/test.md` 登记后跑同一命令，结果汇总入库。本机只验收 macOS 一行。

### 甄别记录（2026-12-12）

- 分类 **B**：脚本与夹具可本机做，但「五平台同一套采集」必须其它平台与真机；本机只能点亮 macOS 一行，且冷启动与 JS 得分还等 1501/1502。
- 前提核对：`script/benchCollect.js`、`issue/bench_summary.md` 都不存在，属本卡新增；`issue/baseline_mac.md` 在，体积口径直接沿用；`engine/src/third_party/speedometer` 与 `jetstream` 在树里，可以本地跑；客户端目前没有首帧日志，卡的冷启动改用 1502 的 `--screenshot` 落盘计时，不新增埋点；`ps`/`zstd` 本机都有。
- 依赖现状：前置的 0307 已归档；0704、0803、0903、1004、1104 都还在 todo，五平台客户端尚不存在，所以本卡只能先做脚本与 macOS 行。
- 修订：删掉「首帧回调打点输出到标准输出」的假设，改为 1502 的截图计时；补上快速调用命中率与进程数校验，避免把慢路径或单进程回归混进结果；验收拆成「本机 macOS 一行」与「五平台 CI/人工」。
- 顺序：先做 `script/benchCollect.js` 与夹具（本机，纯 Bun），macOS 行随 1502 落地点亮；其余平台随 0704/0803/0903/1004/1104 逐个补。
