# P04 Tier A 原生 GN 裁剪与资源内嵌

本工期落地零补丁的上游 GN 裁剪：0401 固化构建基线与永久剔除清单（基线参数推导关系显式成文，上游已删模块不再出现，清单只收客户端用不上的组件），0402/0403 接入媒体文档与网络 V8 中真实可设的 `declare_args` 参数（`jit`/`wasm` 推导链写准，DrumBrake 与 `--wasm-jitless` 联动），0405 接入此前被当成 Chrome 残留或跟着上游默认编入的六个可选能力，0404 实现 `.pak`、V8 Snapshot 与 ICU 数据的 zstd 内嵌及 `ext-res` 外置 mmap 模式。

本组可行性（2026-12-12 甄别）：A 3 / B 0 / C 2 / D 0；0401、0402、0405 的映射与脚本已落地，可在本机按 args 与闭包验证，0403、0404 要改上游源码并实编。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 0401 | [永久剔除与构建基线](../../done/04_trim_tier_a/0401_legacy_purge.md) | 0105, 0201 |
| 0402 | [Tier A 媒体与文档原生 GN 开关](../../done/04_trim_tier_a/0402_gn_feature_media_doc.md) | 0105, 0401 |
| 0403 | [Tier A 网络与 V8 原生 GN 开关](./0403_gn_feature_net_v8.md) | 0105, 0401 |
| 0404 | [资源 zstd 内嵌与 ext-res mmap 加载](./0404_res_embed_zstd.md) | 0201, 0203 |
| 0405 | [Tier A 可选能力的原生开关](../../done/04_trim_tier_a/0405_gn_feature_optional.md) | 0105, 0401, 0402 |
