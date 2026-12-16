# 2506 builtin 桥：驻留键与枚举分派

目标包: embed/plugin
目标文件: ./embed/plugin/plugin_builtin_value.cc, ./embed/plugin/plugin_builtin_call.cc, ./embed/plugin/plugin_builtin_bridge.cc, ./embed/plugin/plugin_context.cc, ./embed/plugin/builtin.h, ./embed/plugin/builtin.cc, ./embed/plugin/plugin_host.cc, ./embed/plugin/window_options.cc, ./embed/plugin/v8_test.cc
前置依赖: 1805, 2302

## 一、闭环目标

事件对象与窗口调用的键每次都新建 V8 字符串。一次事件投递给页面订阅者分配约十个键串，合并通道下投递频率等于 UI 帧率，60fps 即每秒约六百次纯字符串分配；每个窗口调用先付一次 `StringOf` 加一次 `v8::Private::ForApi` 的符号表查找，`set` 再分配十四个键串。`BuiltinCall` 是 25 个名字的串比较链，`postHost` 排在链尾。`onMsg` 与 `onHostMsg`、两张保留字表、两份导出标识判定各写了两遍。

## 二、核心设计与规范要求

1. 驻留：复用 `env_value.cc` 的 `InternKey` 与 `KeyOf`，以及 2302 为 `open` 选项做到零分配的 `WindowKeyInit`。窗口句柄的私槽键、事件对象的全部字段名、`set` 与 `boundsSet` 的边名、`ShapeKeyLi` 的名字注册成固定的字段表，`PluginContext` 构造时一并预热；`v8::Private` 按 `handle.cc` 的形态缓存。稳态下每次事件或调用的键分配从约十二次降到零。
2. 分派：`BuiltinExport` 加一个编译期常量的动作枚举，`BuiltinCall` 取到 `info.Data()` 之后直接 `switch`。
3. 去重：`onMsg` 与 `onHostMsg` 的订阅创建合成一个局部函数；保留字表与导出标识判定收敛成 `builtin.h` 里的一份，`plugin_host.cc` 复用。
4. `DeliverBuiltinMsg`：通道名驻留成整型，订阅的通道列表存 id，匹配从串比较降到整型比较；每条消息的订阅快照不再堆分配，回调里的 `off` 用已删除标记挡住，遍历结束再清。

## 三、测试

- `web0_plugin_v8_test` 与 `web0_plugin_host_test` 全绿。新增：回调里 `off` 自己之后其余订阅各收到一次，没有二次释放；`on(['moved'])` 投递 N 次后的堆增长不随 N 增长。
- `grep -c 'name == "' embed/plugin/plugin_builtin_call.cc` 为 0，保留字表只剩一处。

## 四、相对参考路径

- ./embed/plugin/plugin_builtin_value.cc:26
- ./embed/plugin/plugin_builtin_value.cc:47
- ./embed/plugin/plugin_builtin_value.cc:198
- ./embed/plugin/plugin_builtin_call.cc:146
- ./embed/plugin/plugin_builtin_call.cc:399
- ./embed/plugin/plugin_builtin_call.cc:486
- ./embed/plugin/plugin_builtin_bridge.cc:540
- ./embed/plugin/builtin.h:73
- ./embed/plugin/builtin.cc:174
- ./embed/plugin/plugin_host.cc:55
- ./embed/plugin/env_value.cc:64
- ./embed/plugin/window_options.cc:59

## 五、验收标准与执行命令

- 两个 C++ 测试目标全绿，`./test.sh` 全绿。
- `v8_test.cc` 的 bench 增一条事件投递用例：改后每次投递的 V8 堆分配为 0。
