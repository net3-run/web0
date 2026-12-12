# P14 应用脚手架、SVG 图标裁剪与跨 5 端 CLI

甄别（2026-12-12）：A 1、B 3、C 1、D 0；1404 是本组可先行的纯 Rust 包，1401 要重编引擎，1405/1406/1407 等交叉工具链与各端宿主。

本工期面向最终应用开发者交付统一脚手架 CLI `web0`（基于 `clap_args` 与 `serde_nt` 解析 NestedText 清单 `web0.nt`）：涵盖 5 端 × x86/arm 共 10 个目标的一键建项目、SVG 智能裁剪生成 5 端图标与自定义产品图、引擎与插件统一三模式（`dylib` 动态库 / `static` 静态单二进制 / `rebuild` 源码裁剪重编）、本地缓存加可配远端镜像、以及基于 `ghcr.io/rust-cross/cargo-zigbuild`（固定 tag）的混合 Docker 交叉编译模板。用户侧插件构建、JSDoc 存根与 5 端打包均收口至 `web0` CLI，最终开发者零 Bun 依赖即可开箱构建与发布全平台应用。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 1401 | [引擎库形态与 C 启动入口（dylib / static）](./1401_engine_lib_entry.md) | 0203, 0302 |
| 1402 | [应用配置与目标模型（web0_cfg / serde_nt）](../../done/14_app_scaffold_cli/1402_web0_cfg.md) | 0106 |
| 1403 | [SVG 智能裁剪与 5 端图标/产品图（web0_icon）](../../done/14_app_scaffold_cli/1403_web0_icon.md) | 1402 |
| 1404 | [引擎缓存、镜像下载与源码重编（web0_engine）](../../done/14_app_scaffold_cli/1404_web0_engine.md) | 1401, 1402 |
| 1405 | [5 端组包、静态壳与签名（web0_pack）](./1405_web0_pack.md) | 0309, 1401, 1403, 1404 |
| 1406 | [Docker + cargo-zigbuild 交叉编译模板](./1406_cross_docker_zigbuild.md) | 1405 |
| 1407 | [统一脚手架 CLI（web0_cli / clap_args）](./1407_web0_cli.md) | 1405, 1406 |
| 1408 | [清单不再生成应用配置](../../done/14_app_scaffold_cli/1408_no_client_json.md) | 0208 |
