# 0310 真实 V8 宿主测试台

目标包: embed, web0_plugin_sys
目标文件: ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/v8_test.cc, ./embed/plugin/test_policy.h, ./embed/plugin/test_policy.cc, ./embed/BUILD.gn, ./script/pluginBuild.js, ./crate/dev/plugin_example/src/lib.rs
前置依赖: 0309

## 一、闭环目标

在真实的 V8 isolate 上跑通插件 SDK 的宿主侧行为：同步函数的参数/返回/异常、元组与结构体、资源句柄与原型方法、异步 Promise 与跨线程通道、上下文关闭与 GC 终结。测试用仓库自带的 `crate/dev/plugin_example`，由 `script/pluginBuild.js` 先构建出 cdylib 再加载；没有插件产物时清晰跳过，不伪造 V8。

## 二、核心设计与规范要求

1. 把 `plugin_context.h/.cc` 从 `:web0_client` 抽成独立 `source_set("plugin_context")`，`web0_client` 与测试目标都依赖它，不重复编译。它目前引用 `config/policy/security` 的符号；测试目标用 `test_policy.h/.cc` 提供 `IsModuleAllowed`/`IsTrustedOrigin`/`GetConfig`/`ClientName`/`AppDir`/`ExeDir` 的测试实现（`app://localhost` 允许 `plugin:*`、无 UI、无策略快照），或在 `plugin_context` 上加一个测试用的策略钩子；任选其一，文档写明。
2. 新 `test("web0_plugin_v8_test")`（macOS 先做，其余平台随平台卡）：依赖 `:plugin_context`、`:plugin_host`、`//v8`、`//base/test:run_all_unittests`、`//base/test:test_support`、`//testing/gtest`。
3. V8 初始化（`SetUpTestSuite` 一次）：`v8::platform::NewDefaultPlatform()`、`v8::V8::InitializeExternalStartupData(exe_dir)`、`InitializePlatform`、`Initialize`；`Isolate::CreateParams` 设 `array_buffer_allocator` 与 `cpp_heap = v8::CppHeap::Create(platform, …)`（没有 cpp heap 时资源句柄建不出来）；`Isolate::Scope`/`HandleScope`/`Context::New`/`Context::Scope`；`TearDownTestSuite` 里 `Dispose`/`DisposePlatform`。从 `engine/out/<build_key>` 运行以找到 snapshot/ICU。
4. 插件加载：`script/pluginBuild.js --manifest-path crate/dev/plugin_example --out <test dir>/plugin/demo` 先产出 `libweb0_demo.dylib`；测试从 `WEB0_PLUGIN_DEMO` 或 `DIR_EXE/plugin/demo/libweb0_demo.dylib` 读取，不存在时 `GTEST_SKIP` 并打印构建命令。插件必须在任何 `PluginContext` 之前 `PluginHost::Load`。
5. 用例：
   - `add(2,3)`、元组返回、结构体参数/返回、`fail()` 的异常（`e.name`/消息）、`boom()` 的 panic（插件以 `panic=unwind` 构建时转 `Error`；abort 构建跳过该用例）。
   - `async later(ms)`：Promise 挂起，`TestSimpleTaskRunner::RunPendingTasks()` 与 `MicrotasksScope(kRunMicrotasks)` 后 resolve。
   - 资源：`make()` 得到 `Counter`，`count`/`bump` 纯函数与 `#[export] impl` 方法混用；`obj.constructor === undefined`；`close(Take)` 后双方 `resource closed`；`&mut` 重入 `resource is borrowed`。
   - 通道：`channel.call_async` 在后台线程完成后回到 isolate 线程；`emit`；关闭后 `Closed`；desc 恰好 drop 一次。
   - 关闭/GC：`PluginContext::Close` 后再调用失败但不崩；持强引用的包装对象 GC 后 `drop` 计数；`ExternalMemoryAccounter` 余额归零；1000 个实例的小规模循环（10 万留给 bench）。
6. 线程断言：所有插件入口、`Function::Call`、方法回调、通道 `run` 都在 isolate 线程；测试记录线程 id 并在用例里断言。UI 线程不参与本卡（没有 WindowManager/HostService UI）。
7. BUILD 集成：插件产物由 `pluginBuild.js` 在 ninja 之前生成；可以用一个非 hermetic 的 GN `action` 调用它，或文档给出 `bun script/pluginBuild.js … && ninja …` 的顺序。测试目标在 macOS 的 `is_mac` 分支；其余平台留 0801/0901 等平台卡。
8. 退出与清理：`PluginContext::Release()` 在 isolate 存活时调用；`HostService::Get().SetUi(nullptr)`；删除临时插件目录由构建脚本负责，测试不删共享产物。

## 三、测试

- `web0_plugin_v8_test` 的上述用例全绿；缺插件产物时整套 `GTEST_SKIP` 且退出码为 0。
- 同一进程只初始化一次 V8；用例之间 `Context`/`Global` 清理干净，`--gtest_repeat=3` 不泄漏/不崩溃。
- `cargo test` 与 `./test.sh` 不受影响（本卡只加 C++ 测试目标）。
- `./sh/clippy.sh`、`gn check //web0:web0_plugin_v8_test` 通过。

## 四、相对参考路径

- `./engine/src/v8/include/v8-initialization.h:217`
- `./engine/src/v8/include/v8-isolate.h:378`
- `./engine/src/v8/include/v8-cppgc.h:36`
- `./engine/src/v8/include/libplatform/libplatform.h:44`
- `./embed/plugin/plugin_host_test.cc`
- `./embed/plugin/plugin_context.cc`

## 五、验收标准与执行命令

- `bun script/pluginBuild.js --manifest-path crate/dev/plugin_example --out engine/out/<build_key>/plugin/demo` 产出插件。
- `bun script/build.js web0:web0 web0:web0_plugin_v8_test` 通过；测试二进制在 `engine/out/<build_key>` 下运行全绿（或明确跳过）。
- 未做：`crate/sdk/plugin_fake` 独立 dev crate（现有 `tests/value.rs` 的假宿主足够，若插件作者需要再单开）；其余平台的同一测试台随 0801/0901/1001/1101 推进。
