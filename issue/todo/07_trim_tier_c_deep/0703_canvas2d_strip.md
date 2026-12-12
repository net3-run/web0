# 0703 Canvas 2D 与 OffscreenCanvas 原子裁剪

目标包: patch
目标文件: ./patch/rule/blinkCanvas.js, ./patch/lib/ruleRegistry.js
前置依赖: 0605

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）。

- 前提核对：modules/canvas 是单个 `blink_modules_sources("canvas")`，canvas2d 与 offscreencanvas 的源混在同一 sources；`HTMLCanvasElement` 在 `core/html/canvas`，webgl 的上下文类 include 同一个元素头。
- 已修：`./patch/blinkCanvas.js` → `./patch/rule/blinkCanvas.js`，补 registry 登记。
- 已修：给「两者全关才收拢 `HTMLCanvasElement` 的渲染桥与图像层缓存」补上判据：按 `HTMLCanvasElement` 的 `GetCanvasRenderingContext`、`PaintRenderingResultsToCanvas` 等符号的引用方列清单，引用为零才收。
- 结论：前提成立，路径与判据已修。

## 一、闭环目标

`patch/rule/blinkCanvas.js` 把 modules/canvas 的编程式绘图面（`CanvasRenderingContext2D`、`OffscreenCanvas`、`Path2D`、`ImageBitmap`）拆成受 `web0_canvas2d` 控制的原子特性；Skia 本体保留给页面合成（0503）。

## 二、核心设计与规范要求

1. modules/canvas 是单个 `blink_modules_sources("canvas")` 目标，canvas2d 与 offscreencanvas2d 源码混在同一 sources：按目录 `remove` 拆条目，补 `if (web0_canvas2d)` 条件块，IDL 清单同步。
2. 与 webgl 的解耦：`HTMLCanvasElement` 核心类在 core 的 html/canvas，modules/canvas/htmlcanvas 挂上下文工厂，webgl 的渲染上下文 include 同一个元素头。规则：webgl 与 canvas2d 各自只裁自己的 context 创建分支；两者全关才收拢 `HTMLCanvasElement` 的渲染桥与图像层缓存。
3. 关闭后 `getContext('2d')` 返回 null，`OffscreenCanvas` 构造器 undefined。

## 三、测试

- 三构型编译与页面测试：关 `canvas2d`、单开 `canvas2d`、`canvas2d + webgl` 全开；`getContext` 行为符合第二节。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/modules/BUILD.gn`（`canvas` 条目）
- `./engine/src/third_party/blink/renderer/modules/canvas/BUILD.gn`（`blink_modules_sources("canvas")` 的 sources）
- `./engine/src/third_party/blink/renderer/core/html/canvas/html_canvas_element.h`（上下文工厂与渲染桥）
- `./engine/src/third_party/blink/renderer/modules/webgl/webgl_rendering_context_base.cc`（共用元素头）

## 五、验收标准与执行命令

- 三构型编译与页面测试：关 `canvas2d`、单开 `canvas2d`、`canvas2d + webgl` 全开；`getContext('2d')` 与 `OffscreenCanvas` 的行为符合第 3 条。
- `gn desc engine/out/<build_key> //third_party/blink/renderer/modules:modules sources` 不含 `modules/canvas/canvas2d/` 时 `getContext('2d')` 返回 null。
- `bun patch.js --check --root ./engine/src` 零漂移。
