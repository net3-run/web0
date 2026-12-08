# 0307 快速调用：V8 Fast API 与回退

目标包: embed, blink-plugin-derive
目标文件: ./embed/plugin/fast_call.h, ./embed/plugin/fast_call.cc, ./crate/blink_plugin_derive/src/fast.rs
前置依赖: 0303, 0306

## 一、闭环目标

带标量参数的热函数，在 TurboFan 优化过的调用点上跳过 V8 的回调机制直接进入 Rust。类型不符、解释执行、未优化时自动走慢路径，两边语义完全一致。

## 二、核心设计与规范要求

1. 只有 TurboFan 优化过的调用点才走快速路径，对应的编译器 flag 默认随 TurboFan 打开。Maglev 与解释器永远走慢路径，无 JIT 的 iOS 也永远走慢路径。所以慢路径必须先做省（0303），快速调用是桌面与 Android 的加速项。
2. 本版 V8 的限制，按头文件逐条核实：
   - 参数只支持标量、`void*`、普通 V8 值与单字节字符串。TypedArray 与 ArrayBuffer 已不再直接支持。
   - 返回值只支持数值、布尔、指针与 `void`，不能返回 JS 对象。
   - `FastApiCallbackOptions` 只有 `isolate` 与 `data`，没有 `fallback`。出错直接在回调里抛异常，V8 的优化代码负责传播。
3. 注册：`FunctionTemplate::New` 的末参传快速函数，或 `SetCallHandler` 传重载表。类型信息可以在加载期按标签构造，`CFunctionInfo` 的构造函数是公开的，所以不需要为每种签名预生成 C++ 模板。
4. 签名约定：首参固定是接收者，末参可选 `FastApiCallbackOptions*`，单字节字符串按指针传。宏生成的 Rust 快速入口是 `extern "C"`，与标签数组一一对应。
5. 二进制按普通 V8 值传入，入口里用 0305 的同一个宿主函数解包。
6. 出错：快速入口里抛出后返回全零值。抛出点之前不能有副作用，否则回退到慢路径时会执行两次。
7. 选择：`#[blink_plugin::function(fast)]` 显式开启。参数或返回类型不满足时编译期报错并说明原因，不悄悄降级。
8. 同一个函数的快速入口与慢入口共用一个 `FunctionTemplate`，不另建模板（0302 第 6 条的缓存）。
9. 先核实项：V8 缓存类型信息时要求它有静态存储期，所以按标签构造的 `CFunctionInfo` 要放进进程期的表，不能放在栈上。
10. 首参接收者对应的内部字段指针，写入与读取都用 V8 给快速调用规定的那个 tag。

## 三、测试

- 热循环调用 100 万次：计数器断言快速入口确实被调到；关掉 TurboFan 之后只有慢入口被调。
- 类型不符、多传参数、接收者异常：结果与慢路径逐项相同。
- 抛异常后 JS 能 catch，副作用只发生一次。
- 基准：无参、两标量、标量加缓冲三档，对照慢路径与纯 JS 函数，数字进 1202。

## 四、相对参考路径

- `./engine/src/v8/include/v8-template.h:530`
- `./engine/src/v8/include/v8-template.h:577`
- `./engine/src/v8/include/v8-fast-api-calls.h:223`
- `./engine/src/v8/include/v8-fast-api-calls.h:322`
- `./engine/src/v8/include/v8-fast-api-calls.h:461`
- `./engine/src/v8/include/v8-fast-api-calls.h:514`
- `./engine/src/v8/include/v8-fast-api-calls.h:598`
- `./engine/src/v8/include/v8-fast-api-calls.h:793`
- `./engine/src/v8/src/flags/flag-definitions.h:1669`
- `./engine/src/v8/src/d8/d8-test.cc:92`
- `./engine/src/v8/src/d8/d8-test.cc:104`
- `./engine/src/v8/src/compiler/turboshaft/fast-api-call-lowering-reducer.h:120`

## 五、验收标准与执行命令

- `cargo test -p blink-plugin-derive` 与宿主测试目标里上述用例全绿，基准数据已登记。
