# 0503 Skia Graphite + Dawn 纯净图形栈

目标包: patch, script, embed
目标文件: ./patch/rule/skiaGraphite.js, ./patch/lib/ruleRegistry.js, ./script/lib/featureTable.js, ./embed/client/runtime_flag.h, ./embed/client/runtime_flag.cc
前置依赖: 0204, 0401

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：运行期强制 Graphite 要改客户端并实编，编译期剥离更重。

- 前提核对：`skia_enable_ganesh`/`skia_enable_graphite` 在 `third_party/skia/gn/skia.gni` 声明，但 src 侧没有任何文件 import 这份 gni（实测 0 个 importer），写进 `args.gn` 无效；`skia_use_gl = true` 是普通赋值；`kSkiaGraphite` 在 Apple/Windows 默认开（`gpu/config/gpu_finch_features.cc`），`--enable-skia-graphite` 在 `gpu/config/gpu_switches.cc`。
- 已修：`./patch/skiaGraphite.js` → `./patch/rule/skiaGraphite.js` 并登记 registry。删掉「首版允许空规则集」：空模块不登记，规则随核实结论一次写全。
- 已修：`./embed/client/runtime_flags.cc` 不存在，`--enable-skia-graphite` 落 `embed/client/runtime_flag.cc` 的 `AppendRuntimeFlag`（0403 建的文件，本卡追加 GPU 分支）。
- 已修：依赖 0203 的原生窗口已归档，删「macOS 闭环先行」的等待；`//gpu` 61 / `//cc` 21 / Blink platform 5 的 Ganesh 计数保留为归档结论，写规则前按符号复核。
- 结论：内容过期已修（前提成立）。

## 一、闭环目标

以"先核实、后动手"推进 Graphite 单栈：src 侧能设的参数只有 `enable_swiftshader` 与 `enable_validating_command_decoder`，`skia_use_dawn`/`use_dawn` 在 5 平台默认已 true（注入是冗余）。源码同步后前两项已核实：后者进了 0401 的永久剔除清单，前者在桌面上被根构建图锁住，记在第 1 条与第 7 条；依赖面不小，剥离范围以体积收益定，编译期剥离与运行期强制 Graphite 二选一，结论写进卡。

## 二、核心设计与规范要求

1. `featureTable.js` 暂不为 `software-gpu` 写参数。`enable_swiftshader` 是声明的参数，桌面上却关不掉：`gn gen` 求值的 `content_shell_swiftshader_binaries` 依赖只在开着时存在的 `//ui/gl:swiftshader_vk_library_copy`，要在断言处打补丁才能关（0401 第 4 条已核实 `buildMount.js` 不解锁）。`enable_validating_command_decoder = false` 已归 0401 的 `PURGE_LI`。删掉 `skia_use_dawn = true`、`use_dawn = true` 注入：mac、win、Linux 桌面、Android 非 x86、iOS+Blink 上游默认已 true，只有 android x86/x64 模拟器目标需要补 true。
2. 两个后端都设不进 `args.gn`：`skia_enable_ganesh` 与 `skia_enable_graphite` 是 DEPS 侧 Skia 的 `declare_args`，但 src 侧没有文件导入那份 `skia.gni`，实测（2026-12-08）写进 `args.gn` 只得到一句「Build argument has no effect」，`gn args --list` 里也没有它们，只能走补丁。Graphite 的 Dawn 后端由 `skia_use_dawn` 选定，它是声明的参数，关掉少 18 个目标文件，却要改 18430 条编译命令的宏，留给 `webgpu` 的补丁一并处理。GL 后端不同，`skia_use_gl = true` 是 src 侧普通赋值，要关只能走 0606 的补丁手法；上游自己留有 "Split out into separate enable_skia_ganesh flag" 的 TODO。
3. 核实清单：
   - 已对 `160.0.8195.35` 核实：`skia_enable_ganesh = true` 与 `skia_enable_graphite = false` 声明在 DEPS 侧 `skia.gni`；在 `third_party/skia/BUILD.gn` 里各自给出 `SK_GANESH` 与 `SK_GRAPHITE` 宏并圈定一组源文件，多处按“二者开其一身”合并 GPU 公共代码，没有互相约束的断言。
   - 已核实：按 `GrDirectContext`、`GrRecordingContext`、`GrContextOptions` 与 ganesh 计数，去掉测试后 `//gpu` 有 61 个编译单元点名 Ganesh，`//cc` 有 21 个，Blink platform 有 5 个，Blink core 没有。`skia_support_gpu` 只是 `use_blink` 的别名。依赖面集中在 `//gpu` 的共享图像与解码器，不是改一个参数能绕开的。
   - 待核实：Dawn 在 5 平台的后端覆盖面（Metal/D3D/Vulkan）与软件渲染退路（SwiftShader + Dawn）。
4. 剥离决策：Skia 仓库有现成开关且 //gpu 依赖面可控，才做编译期剥离（`patch/rule/skiaGraphite.js` 用 `wrapGuard`/`remove` 规则改造）；否则保留 Ganesh 源码，运行期强制 Graphite——`kSkiaGraphite` 只在 Apple/Windows 默认开启，Linux/Android 默认关，由 `embed/client/runtime_flag.cc` 追加 `--enable-skia-graphite`。
5. `patch/rule/skiaGraphite.js` 只收核实后成立的规则；不设空规则占位。所有规则遵守 0104 的三态与漂移语义。
6. macOS 先闭环（0203 的原生窗口已归档）：确认 Graphite + Dawn Metal 生效且渲染路径无 Ganesh 调用后，再交 0801、0901、1001、1102 各平台卡验证强制开启。
7. macOS 的后端裁剪已有零补丁的一批，落在 0401 的 `PURGE_LI`：ANGLE 的 GL、CGL、Vulkan、SwiftShader 后端与 Vulkan 信息工具，Dawn 的 SwiftShader，Tint 的 GLSL 与 HLSL 写出端，macOS 只走 Metal。SwiftShader 本体是 GPU 进程的数据依赖（1182 个目标文件，`libvk_swiftshader.dylib`），要等 `enable_swiftshader` 解锁才出图。

## 三、测试

- macOS 客户端验证 CSS 3D 变换、渐变、阴影、圆角裁剪与高帧率滚动渲染正确；启用 `software-gpu` 时 SwiftShader 路径可出图。
- 核实清单的输出（ganesh/graphite 开关状态、//gpu 依赖点清单）作为归档结论；`bun patch.js --check` 通过。

## 四、相对参考路径

- `./engine/src/skia/features.gni`（`skia_use_dawn`、`skia_use_graphite_vulkan`、`skia_use_gl`、`skia_support_gpu`）
- `./engine/src/third_party/skia/gn/skia.gni`（`skia_enable_ganesh`、`skia_enable_graphite`）
- `./engine/src/third_party/skia/BUILD.gn`（`SK_GANESH`、`SK_GRAPHITE` 的定义与源码划分）
- `./engine/src/ui/gl/features.gni`（`enable_swiftshader`、`enable_validating_command_decoder`）
- `./engine/src/gpu/config/gpu_finch_features.cc`（`kSkiaGraphite` 的 Apple/Windows 默认）
- `./engine/src/gpu/config/gpu_switches.cc`（`--enable-skia-graphite` 与 `--skia-graphite-dawn-backend`）

## 五、验收标准与执行命令

- `bun patch.js --check` 通过；macOS 产物正常启动，CSS 3D、渐变、阴影、圆角裁剪与滚动渲染正确；`--enable-skia-graphite` 打开时日志确认 Dawn Metal 后端。
- `gn desc engine/out/<build_key> //gpu:gpu deps --all | rg -i 'ganesh'` 列出剥离前的依赖点，剥离后同一命令为空或只剩保留项；数字记入本卡的归档。
- 核实结论（ganesh/graphite 开关状态、Ganesh 编译单元清单）落档后，「编译期剥离」或「运行期强制」二选一有明确记录；若选剥离，另按 `patch/rule/skiaGraphite.js` 的规则逐条验三态。
