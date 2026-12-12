# P05 V8 分层裁剪与 Graphite + Dawn

本工期按调研事实收敛 V8 与图形栈：0501 新增 `jit-baseline` 基线档并测三档体积差（Turbolev 与 Sea-of-Nodes 剥离经核实不可行，只留证据记录）；0502 打通无 `jit` + DrumBrake Wasm 的编译期与运行期闭环（显式设参、显式传 flag）；0503 以"先核实后动手"推进 Graphite + Dawn，Ganesh 的剥离范围在核实后定案，编译期剥离或运行期强制二选一留记录；0504 把 JPEG/ICO 默认切到 Rust 解码器并裁除 C 回退与 libjpeg-turbo。

本组可行性（2026-12-12 甄别）：A 0 / B 0 / C 4 / D 0；`jit-baseline` 与运行期 flag 的参数项已落地，但四张卡的验收都要实编产物（体积、Wasm 运行、Graphite 渲染、像素回归）。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 0501 | [V8 分层裁剪：jit-baseline 与体积基线](./0501_v8_jit_baseline.md) | 0403 |
| 0502 | [无 JIT 纯 Ignition 与 DrumBrake Wasm 闭环](./0502_v8_jitless_drumbrake.md) | 0403 |
| 0503 | [Skia Graphite + Dawn 纯净图形栈](./0503_skia_graphite_only.md) | 0204, 0401 |
| 0504 | [Rust 解码器设为默认并裁除 C 回退](./0504_rust_decoder_only.md) | 0402 |
