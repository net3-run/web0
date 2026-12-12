# P16 主脚本、内置模块与能力模型

本工期给应用一个明确的入口与权限边界。入口是一个主脚本，它自己就是应用的配置：跑在自己的 isolate 与线程上，启动后由它设置应用名、声明要加载的插件、声明权限、创建初始窗口。创建窗口、切形态、移动这些函数以 `web0:window`、`web0:app` 模块导入到允许的来源，页面不写配置就能用。入口文件所在目录就是站点根，没有 `client.json`；拖拽由页面 pointer 事件加 `move` 完成。每一次调用都带着宿主记下的调用者身份，按窗口被授予的能力放行或拒绝。启动流程、保活与退出顺序、性能规则与度量也在这里收口。P13 的 `web0:window` 与电子宠物演示建立在本工期之上。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 1601 | [主脚本运行时：宿主线程与 isolate](../../done/16_main_script_capability/1601_host_runtime.md) | 0202, 0205 |
| 1602 | [权限 API 与能力模型](../../done/16_main_script_capability/1602_capability_model.md) | 0204, 0302, 1601, 1608 |
| 1603 | [内置模块：web0:window 与 web0:app 的 ESM 导入](../../done/16_main_script_capability/1603_default_inject.md) | 0302, 0306, 1601, 1602, 1606, 1607, 1302 |
| 1604 | [启动流程与应用生命周期](../../done/16_main_script_capability/1604_startup_lifecycle.md) | 0203, 1303, 1603 |
| 1605 | [性能规则与度量](../../done/16_main_script_capability/1605_perf_rule.md) | 1304, 1604 |
| 1609 | [主脚本导入插件模块](../../done/16_main_script_capability/1609_main_plugin_module.md) | 0307, 1601, 1603 |
| 1606 | [启动 JS 的应用配置：应用名、插件与参数](../../done/16_main_script_capability/1606_app_config.md) | 1601, 0302, 1301, 1607 |
| 1607 | [启动 JS 开窗：open](../../done/16_main_script_capability/1607_window_open.md) | 1301, 1601, 0208 |
| 1608 | [启动 JS 的 allow：规则表与冻结](../../done/16_main_script_capability/1608_allow_policy.md) | 0206, 1601, 1606 |
| 1610 | [主脚本运行时、生命周期与消息通道审查修订](../../done/16_main_script_capability/1610_main_runtime_review.md) | 1303, 1604, 1605, 0209 |
