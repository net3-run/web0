# 0501 V8 分层裁剪：jit-baseline 与体积基线

目标包: script, embed
目标文件: ./script/featureTable.js, ./script/gnGen.test.js, ./embed/client/runtime_flags.cc
前置依赖: 0403

## 一、闭环目标

新增 `jit-baseline` 特性：`v8_enable_turbofan = false`，只留 Ignition + Sparkplug 的基线档；测出 `jit` 关、`jit-baseline`、`jit` 开三档的产物体积差；登记默认关闭的 V8 体积项。Turbolev 不是交付物：它是默认关闭的运行期 flag，Sea-of-Nodes 前端因 CSA/mksnapshot 硬依赖无法物理剥离，本卡只留证据记录。

## 二、核心设计与规范要求

1. `jit-baseline`（`blink_wv_jit_baseline`）映射 `v8_enable_turbofan = false`；依赖 `jit`（index.md 蕴含），即 `v8_enable_lite_mode = false`。Maglev 由推导链自动关闭（默认值是 `turbofan` 与 CPU 白名单的合取），强设 `v8_enable_maglev = true` 会被断言拦下；Sparkplug 保留（默认 `!v8_jitless`）。
2. 无 TurboFan 而开 `wasm` 时必须 `v8_enable_drumbrake = true`（0403 的断言规则同样生效），`gnGen.test.js` 固化 `jit-baseline + wasm` 快照。
3. `v8_enable_turbofan = false` 的实际收益是把发布二进制里的 `v8_compiler` 换成只含 turbofan-disabled.cc 的桩；构建期 mksnapshot 不变——上游注释明说即使 turbofan 未设，mksnapshot 也始终带完整 TurboFan 来生成内建。
4. Sea-of-Nodes 不可剥离的三处证据（写进本卡，防止后续再立项剥离）：
   - `turbolev` 是运行期 flag 且默认 false，不是 GN 参数，也没有对应的编译宏。
   - CSA 内建编译先走老 Sea-of-Nodes 管线做排程（`ComputeScheduledGraph`），再转 Turboshaft 图；Node/Graph/Scheduler 是 mksnapshot 生成一切内建的必经路径。
   - Turboshaft 在 Maglev 关闭时仍要编入 Maglev 图构建器（上游注释 "When Maglev is not enabled, Turboshaft still needs Maglev's graph builder"）。
5. 默认关闭的体积项进 gnGen 基线：`v8_enable_maglev_graph_printer = false`（非 Chromium 构建默认 true）、`v8_advanced_bigint_algorithms = false`（桌面默认开，上游注释明说省 10-30 KB）、`v8_use_perfetto = false` 并成对写 `v8_enable_system_instrumentation = false`（关 perfetto 会反向打开 mac/win 系统 instrumentation）。`v8_enable_temporal_support` 由 0403 的 `temporal` 特性映射，未开即 false。
6. `embed/client/runtime_flags.cc` 暴露编译期分层探针：按 `V8_ENABLE_SPARKPLUG`/`V8_ENABLE_MAGLEV`/`V8_ENABLE_TURBOFAN` 宏报告当前档位，供能力探针页核对三档差异。

## 三、测试

- `gnGen.test.js`：`jit-baseline` 快照含 `v8_enable_turbofan = false` 且无 `v8_enable_lite_mode`；`jit-baseline + wasm` 出现 drumbrake；三个体积项默认写入。
- macOS arm64 以 preset-minimal 分别编 `jit` 关、`jit-baseline`、`jit` 三档，记录静态库体积差；`jit-baseline` 产物 `nm` 无 TurboFan 优化编译器符号，探针页报告 Sparkplug 可用且 Maglev/TurboFan 不在。

## 四、相对参考路径

- `./engine/src/v8/gni/v8.gni:161`
- `./engine/src/v8/gni/v8.gni:396`
- `./engine/src/v8/BUILD.gn:730`
- `./engine/src/v8/BUILD.gn:737`
- `./engine/src/v8/BUILD.gn:745`
- `./engine/src/v8/gni/v8.gni:398`
- `./engine/src/v8/src/flags/flag-definitions.h:1770`
- `./engine/src/v8/src/compiler/pipeline.cc:2504`
- `./engine/src/v8/BUILD.gn:6343`
- `./engine/src/v8/BUILD.gn:6397`
- `./engine/src/v8/BUILD.gn:6185`
- `./engine/src/v8/BUILD.gn:505`
- `./engine/src/v8/gni/v8.gni:269`
- `./engine/src/v8/gni/v8.gni:99`
- `./engine/src/v8/BUILD.gn:66`

## 五、验收标准与执行命令

- `bun test script/` 全绿；三档体积差数据随卡归档；开启 `jit-baseline` 的单进程产物跑通客户端，`bun patch.js --check` 通过。
