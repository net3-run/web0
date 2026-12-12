# 0501 V8 分层裁剪：jit-baseline 与体积基线

目标包: script, embed
目标文件: ./script/lib/featureTable.js, ./script/lib/baseGn.js, ./script/gnGen.test.js, ./embed/client/runtime_flag.h, ./embed/client/runtime_flag.cc
前置依赖: 0403

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：三档体积差与探针页要实编产物；参数项可先在 A 层验。

- 前提核对：`jit-baseline` 已落地为 `{ name: 'v8_enable_turbofan', on: false }`（开时写 false，关时取上游默认 `!lite_mode`），原卡面写的「恒写 false」会冻住另一档的推导；`script/gnGen.test.js` 已有 `jit-baseline + wasm` 的 drumbrake 快照。
- 前提核对：`turbofan-disabled.cc` 的桩目标、`turbolev` 默认 false、CSA 先建 Sea-of-Nodes 图再转 Turboshaft、Maglev 图构建器仍编入——四处证据都在 `v8/BUILD.gn`、`v8/src/flags/flag-definitions.h`、`v8/src/compiler/pipeline.cc`。
- 已修：`./embed/client/runtime_flags.cc` 不存在。探针落 `embed/client/runtime_flag.cc/.h`（0403 建的同一对文件），按 `V8_ENABLE_*` 宏报告档位；四卡 0403 → 0501 → 0502 → 0503 顺序改这个文件。
- 已修：第 5 条三项里 `v8_enable_maglev_graph_printer` 已是 false（`!build_with_chromium`，本构建取默认 false，`gn args --list` 实测），写了也是白设；真正要写的是 `v8_use_perfetto = false` 与成对的 `v8_enable_system_instrumentation = false`。`v8_advanced_bigint_algorithms` 已由 `opt-size` 写，本卡不能再写同一行，否则同一参数两个值。
- 已修：验收改为先 `gn args --list` 与 `gn desc` 确认三项可设、再排「三档实编」，不与在用二进制抢输出目录。
- 结论：内容过期已修（映射已落地，体积项待做）。

## 一、闭环目标

新增 `jit-baseline` 特性：开时写 `v8_enable_turbofan = false`，只留 Ignition + Sparkplug 的基线档；测出 `jit` 关、`jit-baseline`、`jit` 开三档的产物体积差；登记默认关闭的 V8 体积项。Turbolev 不是交付物：它是默认关闭的运行期 flag，Sea-of-Nodes 前端因 CSA/mksnapshot 硬依赖无法物理剥离，本卡只留证据记录。

## 二、核心设计与规范要求

1. `jit-baseline`（`web0_jit_baseline`）映射 `v8_enable_turbofan = false`，用 `featureTable.js` 的 `{ name: 'v8_enable_turbofan', on: false }` 表达；依赖 `jit`（index.md 蕴含），即 `v8_enable_lite_mode = false`。Maglev 由推导链自动关闭（默认值是 `turbofan` 与 CPU 白名单的合取），强设 `v8_enable_maglev = true` 会被断言拦下；Sparkplug 保留（默认 `!v8_jitless`）。
2. 无 TurboFan 而开 `wasm` 时必须 `v8_enable_drumbrake = true`（0403 的断言规则同样生效），`gnGen.test.js` 固化 `jit-baseline + wasm` 快照。
3. `v8_enable_turbofan = false` 的实际收益是把发布二进制里的 `v8_compiler` 换成只含 turbofan-disabled.cc 的桩；构建期 mksnapshot 不变——上游注释明说即使 turbofan 未设，mksnapshot 也始终带完整 TurboFan 来生成内建。
4. Sea-of-Nodes 不可剥离的三处证据（写进本卡，防止后续再立项剥离）：
   - `turbolev` 是运行期 flag 且默认 false，不是 GN 参数，也没有对应的编译宏。
   - CSA 内建编译先走老 Sea-of-Nodes 管线做排程（`ComputeScheduledGraph`），再转 Turboshaft 图；Node/Graph/Scheduler 是 mksnapshot 生成一切内建的必经路径。
   - Turboshaft 在 Maglev 关闭时仍要编入 Maglev 图构建器（上游注释 "When Maglev is not enabled, Turboshaft still needs Maglev's graph builder"）。
5. 默认关闭的体积项进 gnGen 基线：`v8_use_perfetto = false` 并成对写 `v8_enable_system_instrumentation = false`（`v8/BUILD.gn` 的默认是 `(is_win || is_mac) && !v8_use_perfetto`，只关 perfetto 会把它反向打开）。`v8_enable_maglev_graph_printer` 在本构建已是 false（`!build_with_chromium`），不写。`v8_advanced_bigint_algorithms` 已由 0401 的 `opt-size` 映射，本卡不重复写；`v8_enable_temporal_support` 由 0403 的 `temporal` 特性映射。两项先逐条 `gn args --list` 确认可设，再进 `BASE_LI`/`PURGE_LI`。
6. `embed/client/runtime_flag.cc` 暴露编译期分层探针：按 `V8_ENABLE_SPARKPLUG`/`V8_ENABLE_MAGLEV`/`V8_ENABLE_TURBOFAN` 宏报告当前档位，由 `content_main_delegate.cc` 在 `--test` 下打印，供能力探针页核对三档差异。

## 三、测试

- `gnGen.test.js`：`jit-baseline` 快照含 `v8_enable_turbofan = false` 且无 `v8_enable_lite_mode`；`jit-baseline + wasm` 出现 drumbrake；三个体积项默认写入。
- macOS arm64 以 preset-minimal 分别编 `jit` 关、`jit-baseline`、`jit` 三档，记录静态库体积差；`jit-baseline` 产物 `nm` 无 TurboFan 优化编译器符号，探针页报告 Sparkplug 可用且 Maglev/TurboFan 不在。

## 四、相对参考路径

- `./engine/src/v8/gni/v8.gni`（`v8_enable_turbofan`、`v8_enable_maglev` 的声明与推导、CPU 白名单）
- `./engine/src/v8/BUILD.gn`（`if (v8_enable_turbofan)` 的 `v8_compiler`、`turbofan-disabled.cc` 桩、`v8_enable_maglev_graph_printer`、mksnapshot 始终带 TurboFan）
- `./engine/src/v8/src/flags/flag-definitions.h`（`turbolev` 默认 false）
- `./engine/src/v8/src/compiler/pipeline.cc`（CSA 内建先走 Sea-of-Nodes 排程）
- `./engine/src/v8/src/compiler/turboshaft/fast-api-call-lowering-reducer.h`（Turboshaft 的 Maglev 图构建器依赖）
- `./engine/src/build/config/compiler/compiler.gni`（`optimize_for_size`）
- `./engine/src/third_party/perfetto/gn/perfetto.gni`（`v8_use_perfetto` 与系统 instrumentation 的反向关系）

## 五、验收标准与执行命令

- `./test.sh` 全绿；`gnGen.test.js` 固化 `jit-baseline` 快照（含 `v8_enable_turbofan = false`、不含 `v8_enable_lite_mode`）与 `jit-baseline + wasm` 的 drumbrake 快照。
- `bun script/gnGen.js --features preset-minimal,jit-baseline --dry-run` 输出含 `v8_enable_turbofan = false`；两项体积参数（`v8_use_perfetto`、`v8_enable_system_instrumentation`）出现在基线或剔除清单里，且 `gn gen` 不报「未声明」。
- 实编三档（`jit` 关、`jit-baseline`、`jit` 开）各用独立 build key，静态库与可执行文件体积差记入 `issue/baseline_mac.md`；`jit-baseline` 产物 `nm` 无 TurboFan 优化编译器符号，`--test` 的档位探针报告 Sparkplug 可用、Maglev/TurboFan 不在。
