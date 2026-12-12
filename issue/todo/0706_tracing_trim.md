# 0706 追踪与诊断服务剔除

目标包: patch
目标文件: ./patch/rule/tracingTrim.js, ./patch/lib/ruleRegistry.js
前置依赖: 0201, 0401, 0610

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：摘依赖要在公开头补空实现并链接。

- 前提核对：`//base` 无条件依赖 `//third_party/perfetto:libperfetto`；`content/utility/BUILD.gn` 挂 `//services/tracing:lib`；`content/browser/BUILD.gn` 挂 `//services/tracing/*` 与 `//content/browser/tracing:resources`；`third_party/perfetto/src/trace_processor/BUILD.gn` 的 `assert(enable_perfetto_trace_processor)`；存活符号 1.4 MB 在 `issue/baseline_mac.md`。
- 已修：`./patch/tracingTrim.js` → `./patch/rule/tracingTrim.js`，补 registry 登记。
- 已修：「协议按 Perfetto 自己的清单机制裁剪，清单位置先核实」不成立：协议是 Perfetto 的 GN `proto_library` 源列表（`third_party/perfetto/protos/perfetto/**/BUILD.gn`），没有独立清单文件；剔协议就是给这些目标加 `web0_*` guard。
- 结论：前提成立，清单机制已修。

## 一、闭环目标

客户端不带追踪服务：追踪界面与 `services/tracing` 不进闭包。Perfetto 的客户端库是 `//base` 的无条件依赖，先量它在最终产物里占多少，再决定裁到什么程度。

## 二、核心设计与规范要求

1. 依赖链，2026-12-08 实测：`libperfetto` 由 `base/BUILD.gn` 的 `//base:base` 公开依赖拉入，共 826 个目标文件，其中协议 538 个、库 288 个，全树没有 `enable_base_tracing` 这个参数。追踪界面的资源由 `content/browser/BUILD.gn` 的 `//content/browser/tracing:resources` 拉入，`services/tracing`（57 个目标文件）由 `content/utility/BUILD.gn` 拉入。
2. 分两步。先摘服务与界面，这是 Tier B 的手法，体量小、风险低。再量客户端库在链接产物里的占比，超过预算才动它。
3. 动客户端库是 Tier C：`TRACE_EVENT` 宏散布全仓，改它等于改 `//base`。`tracing_buildflags` 只有两个开关，`USE_PERFETTO_TRACE_PROCESSOR` 与 `OPTIONAL_TRACE_EVENTS_ENABLED`，都关不掉客户端库本身。
4. 协议部分按 Perfetto 的 GN `proto_library` 源列表裁（`third_party/perfetto/protos/perfetto/**/BUILD.gn`），不改生成器；这些目标没有独立的清单文件，给它们加 `web0_*` guard 即等于裁清单。
5. 摘掉追踪服务之后 DevTools 的性能面板拿不到 trace，文档里写明。
6. 量的方法：用链接映射按目标文件归因，或者对比打开与关闭客户端库的两次构建，数字进 1202。2026-12-08 已按链接映射量过：Perfetto 的存活符号 1.4 MB（宽匹配 3.1 MB），其中 trace processor 0.72 MB、sqlite 0.39 MB。依赖路径是 `//web0` → `//base:base` → `//third_party/perfetto:libperfetto` → `//third_party/perfetto/src/trace_processor:storage_minimal`；`enable_perfetto_trace_processor = false` 被 Perfetto 自己的断言拒绝（`third_party/perfetto/src/trace_processor/BUILD.gn` 的 `assert(enable_perfetto_trace_processor)`，「防止被嵌入方的构建误带进来」），所以这一项必须走补丁，不是参数。

## 三、测试

- 闭包里 `services/tracing` 与 `content/browser/tracing` 为 0。
- 客户端库的体积数字已登记；DevTools 的元素、控制台与网络面板正常。

## 四、相对参考路径

- `./engine/src/base/BUILD.gn`（`//third_party/perfetto:libperfetto` 与 `tracing_buildflags`）
- `./engine/src/content/browser/BUILD.gn`（`//services/tracing/*` 与 `//content/browser/tracing:resources`）
- `./engine/src/content/utility/BUILD.gn`（`//services/tracing:lib`）
- `./engine/src/services/tracing/`（追踪服务目标目录）
- `./engine/src/third_party/perfetto/src/trace_processor/BUILD.gn`（`assert(enable_perfetto_trace_processor)`）
- `./engine/src/third_party/perfetto/protos/perfetto/`（各 `proto_library` 的源列表）
- `./engine/src/base/tracing/`（`TRACE_EVENT` 的宏与 buildflags）

## 五、验收标准与执行命令

- `bun patch.js --check` 通过，`tracingTrim` 的规则处于同一状态。
- `gn desc engine/out/<build_key> //web0:web0_core deps --all | rg '^//services/tracing|^//content/browser/tracing'` 为空；`nm -m .../web0 | rg 'perfetto::'` 的存活符号数字与 `issue/baseline_mac.md` 的 1.4 MB 对得上。
- 客户端库的处置结论（摘掉 trace processor 与否）落档；DevTools 的元素、控制台与网络面板正常，性能面板不可用写进文档。
