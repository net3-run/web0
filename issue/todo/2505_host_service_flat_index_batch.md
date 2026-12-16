# 2505 HostService：表扁平化、O(1) 路由与批量取调用

目标包: embed/plugin
目标文件: ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/grant_table.cc, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/plugin_builtin_bridge.cc
前置依赖: 1805, 2401

## 一、闭环目标

`HostService` 是窗口操作、事件发布、订阅、保活与消息通道共用的服务，它的六张表与 `grant_table` 的 `GrantLi` 都还是红黑树。一条 page 到 script 的消息全路径取五次 `lock_`，其中两次在锁内做线性扫描；`DrainBuiltinCalls` 对每个在途 token 各取一次锁。1805 把这批表让给了后来撤销的 1903，不做的理由已经消失。

## 二、核心设计与规范要求

1. 六张表与 `GrantLi` 改 `absl::flat_hash_map`，`GrantLi` 的键用 `absl::Hash`。`Call::state` 的全部读写都在 `lock_` 之下，原子降成普通枚举字段，它也是 `Call` 不可移动、只能用节点容器的唯一原因。
2. 路由索引：`RegisterContext` 与 `UnregisterContext` 维护宿主上下文的 id 与「token 对到上下文 id」的映射，`PostHostMessage` 与 `DeliverToPage` 的 `std::find_if` 改成查表。`RouteHostMessage` 里找消息与读 `ui_` 合成一个临界区。每条消息取锁五次降到三次，扫描两次降到零。
3. 批量入口 `TakeReadyCalls`：一个临界区里按 token 列表完成全部查找与摘除，未就绪的跳过。`DrainBuiltinCalls` 与 SDK 慢路径的 `CallTake` 复用，每次 drain 取锁 N 加一次降到一次。
4. 关停顺序：扁平容器无序，`CancelLocked` 的唤醒与释放不再按 id 升序。逐条确认没有顺序依赖后写进注释，测试里若有按顺序的断言改成按集合。

## 三、测试

- `web0_plugin_host_test` 全绿。新增：注销宿主上下文后 `PostHostMessage` 仍 fail-closed；并发 100 个 op 完成后一次 drain 全部取回；关停时页面索引随 `CancelLocked` 清空。

## 四、相对参考路径

- ./embed/plugin/host_service.h:303
- ./embed/plugin/host_service.h:474
- ./embed/plugin/host_service.cc:477
- ./embed/plugin/host_service.cc:762
- ./embed/plugin/host_service.cc:806
- ./embed/plugin/host_service.cc:915
- ./embed/plugin/plugin_builtin_bridge.cc:373
- ./embed/plugin/grant_table.cc:26

## 五、验收标准与执行命令

- `grep -n 'std::map' embed/plugin/host_service.h embed/plugin/grant_table.cc` 无输出。
- `ninja -C engine/out/<构建键> web0:web0_plugin_host_test` 全绿，`./test.sh` 全绿。
