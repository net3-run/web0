# 0307 快速调用：自动 V8 Fast API 与强制断言

目标包: embed, web0-plugin-derive
目标文件: ./embed/plugin/fast_call.h, ./embed/plugin/fast_call.cc, ./crate/web0_plugin_derive/src/fast.rs
前置依赖: 0303, 0306

## 一、闭环目标

所有满足签名的同步导出函数（包括接收标量、单字节字符串、`Buf` 二进制与不透明资源句柄 `&T` / `&mut T` 的热函数），无需额外标注即自动生成 V8 Fast API 快速入口；在 TurboFan 优化过的调用点上跳过 V8 回调封送直接进入 Rust，解释执行、未优化、类型不符或无 JIT 平台（iOS）自动走零分配慢路径，两边语义完全一致。

## 二、核心设计与规范要求

1. 只有 TurboFan 优化过的调用点才走快速路径，对应的编译器 flag 默认随 TurboFan 打开。Maglev 与解释器永远走慢路径，无 JIT 的 iOS 也永远走慢路径。所以慢路径必须先做省（0303），快速调用是桌面与 Android 的加速项。
2. 本版 V8（161）Fast API 源码已核实的特性与限制：
   - 参数支持标量、`void*`（内部字段/指针）、`Local<Value>`（含二进制与不透明包装对象）、`FastOneByteString`（`kSeqOneByteString`）。TypedArray 与 ArrayBuffer 已不再直接支持（`./engine/src/v8/include/v8-fast-api-calls.h:223`）。
   - 返回值只支持数值、布尔、指针与 `void`，不能返回 JS 对象或 Promise（`./engine/src/v8/include/v8-fast-api-calls.h:514`）。因此 `async fn`、返回结构体/元组/`String`/`Vec<u8>`/`Own<T>` 的函数走慢路径。
   - `FastApiCallbackOptions` 只有 `isolate` 与 `data`，没有 `fallback`（`./engine/src/v8/include/v8-fast-api-calls.h:461`）。
   - 异常行为纠正（已核实 `./engine/src/v8/src/compiler/turboshaft/fast-api-call-lowering-reducer.h:120`）：进入 C 函数前参数类型不符才回退慢路径；一旦进入快速入口并通过 `isolate->ThrowException` 抛出异常，Turboshaft 直接跳转 `PropagateException`，**绝不再重复调用慢路径**。因此支持 `Result<Scalar>` 的函数可安全走快速路径，不存在副作用执行两次的风险。
3. 自动推导与显式断言：
   - `#[web0_plugin::export]` 对所有参数与返回值落在 Fast API 支持集内的同步函数**默认自动生成**快速入口与慢入口，写插件无需心智负担；
   - `#[web0_plugin::export(fast)]` 作为编译期强制断言：若签名不满足（如返回 `String`/`Own<T>` 或为 `async fn`），编译期直接报错并说明原因，防止开发者以为走了快路径而悄悄降级。
4. 注册：`FunctionTemplate::New` 的末参传 `CFunction`（或 `SetCallHandler` 传重载表）。类型信息在加载期按标签构造，`CFunctionInfo` 的构造函数是公开的，不需要为每种签名预生成 C++ 模板。
5. 签名约定：首参固定是接收者，末参可选 `FastApiCallbackOptions&`，单字节字符串按 `FastOneByteString*` 传。宏生成的 Rust 快速入口是 `extern "C"`，与标签数组一一对应。
6. 二进制与不透明句柄加速：标量、单字节字符串、`Buf`（作为 `Local<Value>` 传入并内联解包）与 `&T`/`&mut T`（通过 `GetAlignedPointerFromInternalField` + tag 校验与借用计数）均可走 Fast API。
7. 异常返回：快速入口在调用 `web0_pl_throw` 设置异常后返回全零默认值，Turboshaft 检测到 isolate 异常槽非空即直接传播异常。
8. 同一个函数的快速入口与慢入口共用一个 `FunctionTemplate`，不另建模板（0302 第 7 条的缓存）。
9. 静态存储期约束：V8 缓存 `CFunctionInfo` 时要求其具有进程期稳定地址，按标签构造的 `CFunctionInfo` 放进进程级表，不放在栈上。
10. 首参接收者或参数包装对象内部字段的读写，使用 0304 规定的独立 `EmbedderDataTypeTag` 并与 Fast API 约定对齐。

## 三、测试

- 热循环调用 100 万次：计数器断言未加 `(fast)` 标注的普通 `#[export]` 标量函数确实命中快速入口；关掉 TurboFan 之后只有慢入口被调。
- `#[export(fast)]` 标在返回 `String` 或 `async fn` 上时触发编译错误（`trybuild` 测试）。
- 类型不符、多传参数、接收者异常：结果与慢路径逐项相同；快速入口抛异常并产生状态副作用后，JS 侧能 `catch` 且副作用只发生一次（验证不再回退慢路径）。
- 基准：无参、两标量、标量加缓冲、不透明句柄借用四档，对照慢路径与纯 JS 函数，数字进 1202。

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

- `cargo test -p web0-plugin-derive` 与宿主测试目标里上述用例全绿，基准数据已登记。
