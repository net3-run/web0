# P07 Tier C 深水区微内核裁剪

本工期攻克耦合最深的部分：`net-http`（运行期 scheme 白名单，编译期剥离 HTTP/TLS 记为长期项）、`http3-quic`（Tier C 补丁，上游无 QUIC 开关）、`svg`、`canvas2d`、Blink core 的 Worker/XSLT/MathML 杂项，以及 `intl-icu` 关闭时的 ICU 数据子集。

本组可行性（2026-12-12 甄别）：A 0 / B 0 / C 6 / D 0；六张卡都深入 `//net`、Blink core 或 ICU 数据构建，必须实编验证；0701 的 `net-http` 机制按核实改正为 URL loader factory 拦截。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 0701 | [网络栈裁剪 net-http 与 http3-quic](./0701_net_http_strip.md) | 0205, 0403 |
| 0702 | [Blink Core SVG 原子裁剪 patch/blinkSvg.js](./0702_svg_strip.md) | 0605 |
| 0703 | [Canvas 2D 与 OffscreenCanvas 原子裁剪 patch/blinkCanvas.js](./0703_canvas2d_strip.md) | 0605 |
| 0704 | [ICU 数据子集](./0704_icu_subset.md) | 0403, 0404 |
| 0705 | [Blink core 杂项剥离：Worker、XSLT 与 MathML patch/blinkCoreMisc.js](./0705_blink_core_misc.md) | 0603 |
| 0706 | [追踪与诊断服务剔除](./0706_tracing_trim.md) | 0201, 0401, 0610 |
