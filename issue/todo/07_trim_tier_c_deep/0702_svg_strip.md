# 0702 Blink Core SVG 原子裁剪

目标包: patch
目标文件: ./patch/blinkSvg.js
前置依赖: 0605

## 一、闭环目标

`patch/blinkSvg.js` 把 Blink core 深度耦合的 SVG 栈（DOM、布局、绘制、名字工厂）拆成受 `blink_wv_svg` 控制的原子特性，纯 HTML/CSS UI 场景不再携带 SVG。上游没有任何 SVG 编译开关。

## 二、核心设计与规范要求

1. `core/BUILD.gn` 三处收进条件：svg build.gni 的 import 与 `blink_core_sources_svg` sources 注入、`make_core_generated_svg_names` 的 json5 与 element factory 生成目标。SVG 的 WebIDL 在 svg/build.gni 列表内，随源码条件同进退。
2. 调用边界空桩：HTML 解析遇到 `<svg>` 前缀按 HTMLUnknownElement 忽略，CSS `mask`/`clip-path` 引用 SVG 资源与 `<img src="*.svg">` 的路径走 `wrapGuard` 的 `#else` 空实现，不崩溃。
3. buildflag 用 `//blink_webview` 的 `BLINK_WV_SVG`，C++ 侧 `BUILDFLAG` 判定；规则状态记 `engine/patch_state.json`，漂移即报。

## 三、测试

- 关 `svg`：纯 HTML/CSS 页面正常，`<svg>` 标签与 `url(*.svg)` 背景安全忽略；开 `svg`：图标与 SMIL/CSS 动画正常渲染。
- 两构型编译通过，体积差记录归档。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/core/BUILD.gn:82`
- `./engine/src/third_party/blink/renderer/core/BUILD.gn:353`
- `./engine/src/third_party/blink/renderer/core/BUILD.gn:1058`

## 五、验收标准与执行命令

- 两构型编译链接通过；`bun patch.js --check --root ./engine/src` 零漂移。
