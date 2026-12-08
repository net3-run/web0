# 0705 Blink core 杂项剥离：Worker、XSLT 与 MathML

目标包: patch
目标文件: ./patch/blinkCoreMisc.js
前置依赖: 0603

## 一、闭环目标

`patch/blinkCoreMisc.js` 从 Blink core 剥离四个特性：`web-worker`、`shared-worker`（core/workers）、`xslt`（core/xml）、`mathml`（core/mathml、core/layout/mathml、core/paint）。各特性独立 buildflag（`blink_wv_web_worker`、`blink_wv_shared_worker`、`blink_wv_xslt`、`blink_wv_mathml`），并各设退路：牵连超过两个额外目录时降级为运行期禁用，编译产物不变。

## 二、核心设计与规范要求

1. Worker：DedicatedWorker 与 SharedWorker 都在 core/workers（modules 下已无 worker 目录）。裁剪面是两类 worker 的 global scope、factory 与 idl；`WorkerGlobalScope` 基础设施被 service-worker（0603，modules）与 DOM 共用，保留。特性蕴含沿用总纲：`shared-worker`、`service-worker` 依赖 `web-worker`，后者关闭则两者随之关闭。
2. XSLT：161 没有 `blink_enable_xslt`，XSLT 无条件编译且只剩运行期 feature；libxslt 是 core 的无条件 deps（正式目标与测试目标各一处），core/dom 的 transform_source_libxslt 也直接链接。裁剪：libxslt deps 与 core/xml 的 xslt 源码、`xslt_processor.idl` 收进 `blink_wv_xslt`，处理指令路径空桩。牵连过广（xml 解析与 libxml 耦合）则降级：保留编译，运行期 feature 常关。
3. MathML：core/mathml 的 build.gni（import、sources 注入、element factory json5）、core/layout/mathml 与 core/paint 的 mathml_painter 收进 `blink_wv_mathml`；关闭后 `<math>` 按普通 inline 降级排版。MathML 是叶子功能，牵连预期小。
4. 规则按 `<特性>_<用途>` 命名独立 id，三态记 `engine/patch_state.json`；任一项启用退路时记录决策与口径，验收按降级后标准执行。

## 三、测试

- `web-worker` 关：`Worker` 构造器 undefined；`shared-worker` 关：`SharedWorker` undefined。
- `xslt` 关：带 xml-stylesheet 处理指令的文档不再变换；`mathml` 关：`<math>` 文本正常排版不崩溃。
- 四开关组合编译链接通过。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/core/BUILD.gn:56`
- `./engine/src/third_party/blink/renderer/core/BUILD.gn:199`
- `./engine/src/third_party/blink/renderer/core/BUILD.gn:326`
- `./engine/src/third_party/blink/renderer/core/BUILD.gn:1029`
- `./engine/src/third_party/blink/renderer/core/BUILD.gn:1701`
- `./engine/src/third_party/blink/renderer/core/paint/build.gni:97`
- `./engine/src/third_party/blink/renderer/core/xml/build.gni:57`

## 五、验收标准与执行命令

- 四特性开关组合编译通过，退路启用时口径记录归档；`bun patch.js --check --root ./engine/src` 零漂移。
