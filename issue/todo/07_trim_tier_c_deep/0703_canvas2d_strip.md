# 0703 Canvas 2D 与 OffscreenCanvas 原子裁剪

目标包: patch
目标文件: ./patch/blinkCanvas.js
前置依赖: 0605

## 一、闭环目标

`patch/blinkCanvas.js` 把 modules/canvas 的编程式绘图面（`CanvasRenderingContext2D`、`OffscreenCanvas`、`Path2D`、`ImageBitmap`）拆成受 `blink_wv_canvas2d` 控制的原子特性；Skia 本体保留给页面合成（0503）。

## 二、核心设计与规范要求

1. modules/canvas 是单个 `blink_modules_sources("canvas")` 目标，canvas2d 与 offscreencanvas2d 源码混在同一 sources：按目录 `remove` 拆条目，补 `if (blink_wv_canvas2d)` 条件块，IDL 清单同步。
2. 与 webgl 的解耦：`HTMLCanvasElement` 核心类在 core 的 html/canvas，modules/canvas/htmlcanvas 挂上下文工厂，webgl 的渲染上下文 include 同一个元素头。规则：webgl 与 canvas2d 各自只裁自己的 context 创建分支；两者全关才收拢 `HTMLCanvasElement` 的渲染桥与图像层缓存。
3. 关闭后 `getContext('2d')` 返回 null，`OffscreenCanvas` 构造器 undefined。

## 三、测试

- 三构型编译与页面测试：关 `canvas2d`、单开 `canvas2d`、`canvas2d + webgl` 全开；`getContext` 行为符合第二节。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:77`
- `./engine/src/third_party/blink/renderer/modules/canvas/BUILD.gn:8`
- `./engine/src/third_party/blink/renderer/core/html/canvas/html_canvas_element.h:92`
- `./engine/src/third_party/blink/renderer/modules/webgl/webgl_rendering_context_base.cc:86`

## 五、验收标准与执行命令

- 三构型编译链接通过；`bun patch.js --check --root ./engine/src` 零漂移。
