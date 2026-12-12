# P17 架构收口：单表、单一 DTO 与分层归位

本工期不新增功能，只把 P16 之后暴露的重复实现收成一份：状态码、形状、事件、能力、窗口种类各一张表；`WindowOp` 成为唯一窗口 ask；主脚本与页面共用 `PluginContext::BindBuiltin`；`embed/plugin` 通过 `PluginPlatform` 与客户端分层；两个内存 loader 与宿主消息通道共用基础设施；事件/ask/context 的投递、预算与取消尾巴合并；槽表、唤醒表与进程 id 收敛；Rust SDK 只留一套公共路径；最后抽出测试夹具、GN source_set 与表驱动文档。审计的 8 条建议按符号核对后重排为 9 张卡：`HostWindow` 双实现、`host::OpenWindowOptions`、`test_policy`、两套 grant/loader 骨架都确认存在；`AppEvents` 与 `HostService` 的订阅/投递确实是两套；`PostToUi` 的直跑必须先解掉锁内投递，否则会重入死锁；`CropBuiltin` 是四个调用点而不是每模块四次。整体预期删 2500–3500 行，不保留任何向下兼容分支。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 1701 | [词表、状态码、事件与形状单表化](../../done/17_arch_refactor/1701_table_single_source.md) | 无 |
| 1702 | [WindowOp 单一 DTO 与 open 选项链统一](../../done/17_arch_refactor/1702_window_op_dto.md) | 1701 |
| 1703 | [主脚本复用 PluginContext::BindBuiltin，删 HostWindow 双实现](../../done/17_arch_refactor/1703_builtin_binding.md) | 1701, 1702 |
| 1704 | [分层归位与 grant 桥](../../done/17_arch_refactor/1704_layer_and_grant.md) | 1701, 1702 |
| 1705 | [URL loader 与 host 消息通道基础设施](./1705_loader_and_channel.md) | 1701, 1702 |
| 1706 | [投递、预算、ask 与 context 合一](./1706_delivery_merge.md) | 1702, 1703 |
| 1707 | [槽表与唤醒表统一](./1707_slot_wake.md) | 1701, 1703, 1706 |
| 1708 | [Rust SDK 公共面收敛](../../done/17_arch_refactor/1708_sdk_surface.md) | 1701 |
| 1709 | [测试夹具、GN 目标与表驱动文档](./1709_test_fixture_gn.md) | 1701, 1703, 1704, 1706, 1707 |
