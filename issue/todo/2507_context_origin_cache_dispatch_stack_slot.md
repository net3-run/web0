# 2507 上下文身份串缓存与 dispatch 栈槽位

目标包: embed/plugin, embed/client
目标文件: ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_dispatch.cc, ./embed/client/plugin_platform.cc
前置依赖: 1703, 1805

## 一、闭环目标

`PluginContext` 的身份串在构造时已经序列化过一次，之后 `Bind`、`Install`、`AnyAllowed`、`AnyBuiltin` 每次都重新序列化并各触发一次 `GURL` 解析，`Install` 还把两个判定各算了两遍：一次页面导航付六到十次重复解析。`RunEntry` 慢路径每次插件函数调用都堆分配一个槽位 `std::vector`，而同仓库的 `ClosureCall` 与 `value_call` 早就是栈上 `std::array`。

## 二、核心设计与规范要求

1. `PluginContext` 持有身份串（复用 `record_->origin`），受信任、是否有规则放行、是否能导入内置模块三个判定在构造时算一次存成 bool，宿主上下文跳过策略。`Install` 用局部 bool 只算一遍，`Bind` 的两个判定传缓存的串。
2. 前提先核实：策略与信任来源的快照在建窗后冻结。`todo.md` 第 3 节与 `web0_policy.h` 的注释如此声明，动手前读 `embed/client/security.cc` 与 `policy.cc` 确认。
3. `PluginPlatform::OriginOf` 不再每次重建 `GURL`。
4. `RunEntry`：实参数不超过 `WEB0_PL_MAX_ARGS` 加一时用栈上 `std::array`，超长实参列表才落堆。字符串字节仍归 `TextArena`。

## 三、测试

- `web0_plugin_v8_test` 全绿（策略替身覆盖 `Install` 的两个分支）；端到端导航之后 `__web0Bind` 与模块导入的行为不变。
- `grep -c 'Serialize()' embed/plugin/plugin_context.cc` 为 1，只剩构造处。

## 四、相对参考路径

- ./embed/plugin/plugin_context.cc:107
- ./embed/plugin/plugin_context.cc:187
- ./embed/plugin/plugin_context.cc:246
- ./embed/plugin/plugin_context.cc:496
- ./embed/plugin/plugin_dispatch.cc:121
- ./embed/client/plugin_platform.cc:18
- ./embed/plugin/env_handle.cc:61
- ./embed/client/security.cc
- ./embed/client/policy.cc

## 五、验收标准与执行命令

- `./test.sh` 全绿，C++ 测试目标全绿。
- 慢路径插件调用的堆分配为 0，用分配计数探针量。
