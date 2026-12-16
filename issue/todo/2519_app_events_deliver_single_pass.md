# 2519 AppEvents 投递：一遍锁、一遍遍历

目标包: embed/client
目标文件: ./embed/client/lifecycle.cc, ./embed/client/lifecycle.h, ./embed/client/host/runtime_app_event.cc, ./embed/client/host/runtime_test.cc
前置依赖: 1604, 1706

## 一、闭环目标

每个未捕获错误先 `HasSubscriber` 再 `Deliver`：对 hub 锁两次、线性遍历订阅表两次，而 `Deliver` 的返回值就是「是否有人听到」。每次投递还固定付出三份堆分配（一个任务列表、两个 `shared_ptr`），没有人订阅、也没有回调时照样分配。interval 回调连续抛错的 error 风暴、每次关窗的 `window_all_closed`、每次退出的 `before_quit` 都走这条路。1706 已经在 `HostService` 侧把判存在与投递合成一次，`AppEvents` 这边还是旧形态。

## 二、核心设计与规范要求

1. `ReportError` 改成只调 `Deliver`，用返回值决定要不要打日志。
2. `Deliver` 的单订阅者快路径：只有一个订阅者、没有完成回调时，直接绑定任务，不走任务列表与两个 `shared_ptr`。
3. 订阅表是红黑树还是扁平表按 1808 的口径核对，不是就一并改。
4. 顺手：`ClearSink` 与 `Reset` 里重复的 drop 循环合成一个。

## 三、测试

- ask 与订阅相关用例不变；`runtime_test.cc` 的错误事件用例不改一字。
- 单订阅者投递路径的分配次数从三次降到不超过一次，写进实现记录。

## 四、相对参考路径

- ./embed/client/lifecycle.cc:39
- ./embed/client/lifecycle.cc:91
- ./embed/client/lifecycle.cc:102
- ./embed/client/host/runtime_app_event.cc:214

## 五、验收标准与执行命令

- `./test.sh` 全绿，C++ 测试目标全绿。
