# 0705 Blink core 杂项剥离：Worker、XSLT 与 MathML

目标包: patch
目标文件: ./patch/rule/blinkCoreMisc.js, ./patch/lib/ruleRegistry.js
前置依赖: 0603

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）。

- 前提核对：`core/workers` 有 `dedicated_worker*`、`shared_worker*`（modules 下无 worker 目录）；`core/xml` 有 `xslt_processor*`、`xsl_style_sheet_libxslt`；`core/mathml` 与 `core/layout/mathml` 都在；`//third_party/libxslt` 在 `core/BUILD.gn` 出现三处；没有 `blink_enable_xslt`。
- 已修：`./patch/blinkCoreMisc.js` → `./patch/rule/blinkCoreMisc.js`，补 registry 登记。
- 已修：删掉「牵连超过两个额外目录时降级为运行期禁用」的退路——现行规范不留两套语义（`skill/js.md` 禁止为不可能的情况兜底，index 第十节把「运行期禁用」列为没选的做法）。核实后一次性决定裁或留，留就写清理由。
- 结论：前提成立，退路要求与路径已修。

## 一、闭环目标

`patch/rule/blinkCoreMisc.js` 从 Blink core 剥离四个特性：`web-worker`、`shared-worker`（core/workers）、`xslt`（core/xml）、`mathml`（core/mathml、core/layout/mathml、core/paint）。各特性独立 buildflag（`web0_web_worker`、`web0_shared_worker`、`web0_xslt`、`web0_mathml`），按符号裁到可编译；牵连面在一次核实后定案，不留「编译保留、运行期禁用」的第二套语义。

## 二、核心设计与规范要求

1. Worker：DedicatedWorker 与 SharedWorker 都在 core/workers（modules 下已无 worker 目录）。裁剪面是两类 worker 的 global scope、factory 与 idl；`WorkerGlobalScope` 基础设施被 service-worker（0603，modules）与 DOM 共用，保留。特性蕴含沿用总纲：`shared-worker`、`service-worker` 依赖 `web-worker`，后者关闭则两者随之关闭。
2. XSLT：161 没有 `blink_enable_xslt`，XSLT 无条件编译且只剩运行期 feature；libxslt 在 `core/BUILD.gn` 里出现三处（正式目标、测试与工具目标），`core/dom/build.gni` 的 `transform_source_libxslt.cc` 也直接链接。裁剪：libxslt deps 与 core/xml 的 xslt 源码、`xslt_processor.idl` 收进 `web0_xslt`，处理指令路径空桩。若核实发现 xml 解析与 libxml 的耦合过广，就保留编译并在本卡写明理由，不另设运行期常关。
3. MathML：core/mathml 的 build.gni（import、sources 注入、element factory json5）、core/layout/mathml 与 core/paint 的 mathml_painter 收进 `web0_mathml`；关闭后 `<math>` 按普通 inline 降级排版。MathML 是叶子功能，牵连预期小。
4. 规则按 `<特性>_<用途>` 命名独立 id，三态记 `engine/patch_state.json`；每项在核实后一次性定「裁」或「留」，留的写理由与收益缺口，验收按最终决定执行。

## 三、测试

- `web-worker` 关：`Worker` 构造器 undefined；`shared-worker` 关：`SharedWorker` undefined。
- `xslt` 关：带 xml-stylesheet 处理指令的文档不再变换；`mathml` 关：`<math>` 文本正常排版不崩溃。
- 四开关组合编译链接通过。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/core/BUILD.gn`（`workers`/`xml`/`mathml` 的 build.gni import、sources 注入与 js5 element factory）
- `./engine/src/third_party/blink/renderer/core/workers/build.gni`（Worker 源清单）
- `./engine/src/third_party/blink/renderer/core/workers/shared_worker.idl`（SharedWorker 的 IDL）
- `./engine/src/third_party/blink/renderer/core/xml/build.gni`（XSLT 源清单）
- `./engine/src/third_party/blink/renderer/core/xml/xslt_processor.idl`（XSLT 的 IDL）
- `./engine/src/third_party/blink/renderer/core/mathml/build.gni`（MathML 源清单）
- `./engine/src/third_party/blink/renderer/core/paint/build.gni`（`mathml_painter`）
- `./engine/src/third_party/blink/renderer/core/dom/`（`transform_source_libxslt` 的调用方）

## 五、验收标准与执行命令

- `web-worker` 关：`Worker` 构造器 undefined；`shared-worker` 关：`SharedWorker` undefined。
- `xslt` 关：带 xml-stylesheet 处理指令的文档不再变换；`mathml` 关：`<math>` 文本正常排版不崩溃。
- 四开关组合编译链接通过；`bun patch.js --check --root ./engine/src` 零漂移；`gn desc` 的对应源清单随开关增减。
