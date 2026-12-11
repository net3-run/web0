# 0307 快速调用：自动 V8 Fast API 与强制断言

目标包: embed, web0_plugin_derive
目标文件: ./embed/plugin/fast_call.h, ./embed/plugin/fast_call.cc, ./crate/sdk/plugin_derive/src/fast.rs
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

- `cargo test -p web0_plugin_derive` 与宿主测试目标里上述用例全绿，基准数据已登记。

### 实现记录

落地范围（本卡实际）：同步函数的标量（`bool`/`i32`/`u32`/`i64`/`u64`/`f64`，另有窄标量 `i8`/`i16`/`u8`/`u16`/`isize`/`usize` 骑在宽标签上、入口内做范围校验）、`&str`、`Result<标量,_>` 与 void 返回。`Buf` 二进制与资源句柄 `&T`/`&mut T` 转后续小卡：插件不链 V8，解包要经宿主新助手；方法（`#[export] impl`）本版不做，`ReadFunction` 对带 `fast_entry` 的方法描述符直接拒载。`f32`/`i128`/`u128` 没有 JS 标签，本就不导出。

判定规则表（`fast_sig`，`#[export]` 可快即自动生成；`#[export(fast)]` 不可快即编译错误并报原因；无标注且不可快静默慢路径）：

| 签名 | 判定 | 原因 |
| --- | --- | --- |
| 标量参数/返回（含窄标量、`isize`/`usize`） | 可快 | 窄的按标签骑 `TAG_I32`/`TAG_U32`/`TAG_I64`/`TAG_U64`，入口内 `narrow` 范围校验，越界 RangeError，与慢路径同一文本 |
| `&str` 参数 | 可快 | `kSeqOneByteString`，指向 V8 栈槽 `FastOneByteString` 的指针；`from_utf8` 失败按慢路径同文本抛错；双字节串永不进快路径（V8 侧 deopt 兜底） |
| `Result<标量,_>` 返回 | 可快 | `Err` 经 `env.throw` 后回全零默认；进 C 函数后抛异常 Turboshaft 直接 `PropagateException`，不回退慢路径（reducer :117-153），副作用只发生一次，测试覆盖 |
| void 返回 | 可快 | `kVoid` |
| `async fn` | 慢 | 答应 Promise，快速调用带不回来 |
| 带 `Env` 参数 | 慢 | 快速入口不发宿主调用，`Env` 就是宿主表 |
| 零参函数 | 慢 | 快速入口恒收接收者与 options（`CFunctionInfoImpl` 要求接收者之外 ≥1 位），零参无可图 |
| `Option`/`Rest`/`Vec`/元组/结构体/`String`/`Value` 参数或返回 | 慢 | 都是经宿主槽的值 |
| `&T`/`&mut T`（非 `str`） | 慢 | 资源借用要过宿主，转后续小卡 |

新 ABI（`0x00010009`，只追加）：`web0_pl_fn_desc_t` 尾部 `void* fast_entry`（签名的真相在标签里，`WEB0_PL_FIELD_END(web0_pl_fn_desc_t, fast_entry)` 门控）；宿主表尾部 `fast_env_of`（`web0_pl_env_t (*)(void* isolate)`）。plugin_sys 同步 `FnDesc.fast_entry`、`Host.fast_env_of`，并新增镜像 `FastOneByteString { data, len }` 与 `FastApiCallbackOptions { isolate, .. }`（只读 isolate）。`layout.rs`/`probe.c` 的 bindgen、C99 探针与 C 插件全部对齐。

快速入口形态（derive 生成 `__web0_fast_<jsname>`）：`(*const c_void 接收者垫底, 按标签的标量…, *const FastOneByteString…, *mut FastApiCallbackOptions) -> 标量`；`i64`/`u64` 用 `Int64Representation::kBigInt`（与慢路径 BigInt 语义一致，>2^53 的 safe-integer 边界由 V8 进 C 前的 deopt 兜底）。函数体走 `entry::fast_run`：`fast_env_of(opts.isolate)` 取 env → `enter_call` + `arena::enter` + `guarded`（panic → "the plugin panicked" 抛出）→ 零分配转换 → 调原函数。env 为 0（isolate 上无活上下文）直接回全零默认、不发异常（无 env 可走；这条边界只在主脚本 isolate 的插件函数上出现，它们本就不该走快路径）。描述符尾字段用函数指针先落精确签名再 `as *mut c_void`，静态初始化期完成。

env 的取得（宿主 `FastEnvOf`，fast_call.cc）：`isolate->GetCurrentContext()` → 嵌入数据槽 3 的 `PluginContext`（tag 校验）→ 未关闭则回它的 env；两次读取不碰句柄、不碰 V8 堆，符合快速调用契约；找不到回 0。

宿主注册（fast_call.cc）：按 `arg_tag_li`/`ret_tag` 惰性构造 `CTypeInfo` 数组 + `CFunctionInfo`，连同数组放进进程级 map（节点与堆缓冲都稳定，等价于 :683-685 的 function-local static 先例）；tag→Type 映射 BOOL/I32/U32/I64/U64(kBigInt)/F64/STR→kSeqOneByteString/NONE→kVoid，接收者→kV8Value，options 恒作末标签；同签名去重共享同一条信息。`ReadFunction` 尾部门控读 `fast_entry`，谎报（标签不可快、零参、方法）整条函数 `ERR_ARG` 并打日志。`c_fn` 只有在宿主表带 `fast_env_of` 时才挂：表缺该项时注册期整体自动降级为纯慢路径，功能无损。`plugin_context.cc` 只改了 Bind 建函数模板一处：`v8::FunctionTemplate::New(..., fn.c_fn)` + `GetFunction`，行为与原 `v8::Function::New` 一致。

测试：`web0_plugin` 113 项（新增 8 项直调 `__web0_fast_*`：标量往返、`&str` 合法/非法 UTF-8、`i8` 越界、`Result::Err`、panic、无上下文回默认且不抛、描述符带/不带 `fast_entry`，外加零分配断言）；`web0_plugin_derive` 12 项单测 + trybuild 8 例编译失败快照；`web0_plugin_sys` 5 项（bindgen/probe/C99/C 插件）；doctest 23 项（新增 `#[export(fast)]` 断言的 compile_fail）。四包 `cargo nextest` 131 项全绿，clippy `--tests --all-targets -- -D warnings` 无告警。plugin_example 追加 `heat`（自动快速入口）与 `heat2`（断言版）供 0310 真机验证。

留给主控与后续：
- TurboFan 命中的热循环、类型不符 deopt、关 TurboFan 只走慢入口、无参/两标量/标量加缓冲/句柄四档基准，全部归 0310（本版无真实 V8 测试台）；宿主测试只覆盖绑定、谎报拒载、信息地址进程期稳定与 `FastEnvOf(nullptr)`。
- ninja 构建点：`bun script/build.js web0:web0 web0:web0_plugin_host_test`（fast_call.cc 已入 `plugin_host` 源列表）。
- 超出本卡文件清单的一处：宿主表 `fast_env_of` 的登记行落在 `plugin_env.cc` 的 `PluginHostTable()`（表建于该文件，计划里的"plugin_host.cc 在建表处"应指此处）；若要严格合规可回退该行，回退后 `RegisterFastFunction` 的门控自动停用全部快速入口，慢路径行为不变。
