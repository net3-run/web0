# P06 Tier B 特征补丁原子裁剪

本工期通过 `patch/*.js` 处理上游没有现成 GN 开关的模块：图像六格式、五个存储特性、Service Worker、WebRTC/媒体/语音、图形与系统能力、身份与下载与后台任务、外设与传感器、崩溃上报与 Chrome 专属服务，以及 `enable_devtools_frontend`、`enable_spellcheck` 这类设不进 args.gn 的普通赋值开关。补丁常驻，特性开关只翻 `args.gn`。

本组可行性（2026-12-12 甄别）：A 0 / B 0 / C 11 / D 0；十一张卡都改上游 GN/源码或补空实现，验收必须实编链接（设备抽测另有硬件前提，不改变主分类）。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 0601 | [图像格式原子裁剪 patch/imgDecoder.js](./0601_patch_img_decoder.md) | 0504 |
| 0602 | [存储与 IndexedDB 原子裁剪 patch/blinkStorage.js](./0602_patch_storage_idb.md) | 0201, 0401 |
| 0603 | [Service Worker 原子裁剪 patch/blinkWorker.js](./0603_patch_worker_sw.md) | 0201, 0401 |
| 0604 | [WebRTC、媒体与语音原子裁剪 patch/blinkMedia.js](./0604_patch_webrtc_media.md) | 0201, 0402 |
| 0605 | [WebGL/WebGPU 与系统能力裁剪 patch/blinkMisc.js](./0605_patch_gfx_misc.md) | 0503 |
| 0606 | [非 declare_args 的上游开关接入：devtools、spellcheck 与 Skottie patch/upstreamFlag.js](./0606_upstream_flag_arg.md) | 0201, 0401 |
| 0607 | [WebAuthn、下载与后台任务 patch/blinkIdentity.js](./0607_identity_download_background.md) | 0201, 0603 |
| 0608 | [外设与传感器 patch/blinkDevice.js](./0608_peripheral_sensor.md) | 0201 |
| 0609 | [崩溃上报可选化与 Chrome 专属服务剔除 patch/chromeLeftover.js](./0609_chrome_leftover.md) | 0201, 0401 |
| 0610 | [遥测与实验框架剔除 patch/telemetryTrim.js](./0610_telemetry_trim.md) | 0201, 0401 |
| 0611 | [账号、同步与策略残留剔除 patch/accountTrim.js](./0611_account_trim.md) | 0201, 0401, 0607, 0610 |
