# P01 骨架、同步与工具台

本工期建立工作区、规划校验脚本、Chromium 源码同步脚本、`patch.js` 特征锚点引擎，以及特性转 `args.gn` 的生成器。0101 到 0105 是按旧方向（Tauri 运行时）建起来的，0106 把工作区重组到新方向：删掉三层 Rust 封装，改成插件 SDK 的三个 crate，特性表成为唯一来源。0104 没有前置依赖，0102、0103、0105 只依赖 0101。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 0101 | [工作区三层骨架与特性表](../../reviewed/01_repo_pipeline/0101_workspace_skeleton.md) | 无 |
| 0102 | [规划与特性矩阵校验工具](../../reviewed/01_repo_pipeline/0102_issue_tool.md) | 0101 |
| 0103 | [Chromium 源码同步与子仓挂载](../../reviewed/01_repo_pipeline/0103_chromium_fork_sync.md) | 0101 |
| 0104 | [特征自动打补丁引擎 patch.js](../../reviewed/01_repo_pipeline/0104_patch_engine.md) | 无 |
| 0105 | [特性到 build_key 与 args.gn 生成器](../../reviewed/01_repo_pipeline/0105_gn_feature_gen.md) | 0101, 0102 |
| 0106 | [工作区重组：删三层封装，特性表成唯一来源](../../done/01_repo_pipeline/0106_workspace_restructure.md) | 0105 |
| 0107 | [仓库目录按层重组：crate 分组、app 目录、补丁规则目录](../../done/01_repo_pipeline/0107_repo_layout.md) | 0106 |
| 0108 | [仓库工具、构建脚本与规划文档的审查修订](../../done/01_repo_pipeline/0108_repo_tooling_docs.md) | 0102, 0103, 0105, 0201 |
