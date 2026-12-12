# 0702 Blink Core SVG 原子裁剪

目标包: patch
目标文件: ./patch/rule/blinkSvg.js, ./patch/lib/ruleRegistry.js
前置依赖: 0605

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）。

- 前提核对：`core/BUILD.gn` import `svg/build.gni`、`sources += rebase_path(blink_core_sources_svg, …)`、`process_json5_files("make_core_generated_svg_names")` 都在；上游没有 SVG 开关。
- 已修：`./patch/blinkSvg.js` → `./patch/rule/blinkSvg.js`，补 registry 登记。
- 已改：删掉「HTML 解析遇到 `<svg>` 前缀按 HTMLUnknownElement 忽略」这种无依据的空桩说法。HTML 树构建对 `<svg>` 走专门的插入模式，`SVGElement`/`SVGSVGElement` 与 `HTMLUnknownElement` 不是一回事；先按符号核实 `HTMLTreeBuilder` 与 `SVGElement` 的耦合面，再决定空桩位置，核实前不写验收。
- 已修：`url(*.svg)` 与 `<img src="*.svg">` 的空实现保留，但要写明入口是 `ImageResource` 与 CSS 的 `mask`/`clip-path` 图像加载，不是解析器忽略。
- 结论：前提成立，解析器空桩的说法不成立已改写。

## 一、闭环目标

`patch/rule/blinkSvg.js` 把 Blink core 深度耦合的 SVG 栈（DOM、布局、绘制、名字工厂）拆成受 `web0_svg` 控制的原子特性，纯 HTML/CSS UI 场景不再携带 SVG。上游没有任何 SVG 编译开关。

## 二、核心设计与规范要求

1. `core/BUILD.gn` 三处收进条件：svg build.gni 的 import 与 `blink_core_sources_svg` sources 注入、`make_core_generated_svg_names` 的 json5 与 element factory 生成目标。SVG 的 WebIDL 在 svg/build.gni 列表内，随源码条件同进退。
2. 调用边界空桩：先核实 `HTMLTreeBuilder` 对 `<svg>` 的插入模式与 `SVGElement` 的耦合面，再决定是让 `<svg>` 子树按 HTMLUnknownElement 降级还是拒绝创建；CSS `mask`/`clip-path` 引用 SVG 资源与 `<img src="*.svg">` 的路径在 `ImageResource` 与 CSS 图像加载处走 `wrapGuard` 的 `#else` 空实现，不崩溃。核实结论写进本卡，不先写空桩。
3. buildflag 用 `//web0` 的 `WEB0_SVG`，C++ 侧 `BUILDFLAG` 判定；规则状态记 `engine/patch_state.json`，漂移即报。

## 三、测试

- 关 `svg`：纯 HTML/CSS 页面正常，`<svg>` 标签与 `url(*.svg)` 背景安全降级；开 `svg`：图标与 SMIL/CSS 动画正常渲染。
- 两构型编译通过，体积差记录归档。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/core/BUILD.gn`（`import("…/svg/build.gni")`、`blink_core_sources_svg`、`make_core_generated_svg_names`）
- `./engine/src/third_party/blink/renderer/core/svg/build.gni`（SVG 源与 element factory 的 json5）
- `./engine/src/third_party/blink/renderer/core/html/parser/html_tree_builder.cc`（`<svg>` 的插入模式）
- `./engine/src/third_party/blink/renderer/core/svg/svg_element.cc`（`SVGElement` 的创建入口）
- `./engine/src/third_party/blink/renderer/core/loader/resource/image_resource.cc`（SVG 图像加载）
- `./engine/src/third_party/blink/renderer/core/css/`（`mask`/`clip-path` 的图像加载）

## 五、验收标准与执行命令

- 两构型编译链接通过；`bun patch.js --check --root ./engine/src` 零漂移。
- `gn desc engine/out/<build_key> //third_party/blink/renderer/core:core sources` 在 `svg` 关时不含 `svg/` 源，开时含。
- 页面回归：纯 HTML/CSS 无崩溃，`<svg>` 与 `url(*.svg)` 的降级行为与本卡第 2 条的核实结论一致。
