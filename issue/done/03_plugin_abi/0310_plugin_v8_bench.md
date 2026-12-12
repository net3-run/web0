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

### 实现记录

**策略钩子的选择（二.1）**：选 `test_policy` 方案（`embed/plugin/test_policy.{h,cc}` 提供 `IsModuleAllowed`/`IsTrustedOrigin`/`GetConfig`/`ClientName`/`AppDir`/`ExeDir`/`ClientVersion` 与 `web0/client/cap.h` 的全部四个函数）。理由：上下文实现一行不改（`plugin_context.cc` 只在 BUILD.gn 挪目标，无代码 diff，保留另一代理的 Builtin* 助手），客户端照常链真实现、测试目标链替身；策略钩子方案要在 `plugin_context` 上开虚函数/函数指针并改每一处调用点，还要动本卡禁碰的 `embed/client/` 启动接线。替身口径：`app://localhost` 允许一切插件导入且是唯一受信源；能力名一律拒收（测试不绑 builtin，`kNoCap` 页面）；config 为零值静态，无 UI、无快照。

**BUILD.gn（embed/BUILD.gn）**：新 `source_set("plugin_context")`（plugin_context.{h,cc}），public_deps `:plugin_host`/`//base`/`//url`/`//v8`；`web0_client` sources 移除两文件、public_deps 首位加 `:plugin_context`。`check_includes = false` 给 `:plugin_context`、`web0_plugin_v8_test`、`web0_plugin_host_test` 三处，原因同类：这三个目标故意 include `web0/client/*.h` 而以别的定义链进去（替身或自家头内类型），`gn check` 表达不了。特别地 **不给** `web0_plugin_host_test` 加 `:plugin_context` 依赖：它只用头内的 `RetainFrame`，挂上依赖会把 plugin_context.o 拉进链接，其未满足的 client 符号直接断链。

**新 test 目标（二.2）**：`test("web0_plugin_v8_test")`（`is_mac` 分支），sources `plugin/{test_policy.cc,test_policy.h,v8_test.cc}`，deps 按卡：`:plugin_context`、`:plugin_host`、`//v8`、`//base/test:run_all_unittests`、`//base/test:test_support`、`//testing/gtest`，另加 `//base`、`//url`、`//ui/gfx:native_ui_types`、`//ui/gfx/geometry:geometry`（test_policy.cc include 的 `config.h` 链到 `native_window.h` 的 gfx 类型）。

**V8 初始化（二.3，v8_test.cc）**：`SetUpTestSuite` 一次：`ThreadPoolInstance` 缺省则自建（裸跑二进制没有池，`later`/通道的后台任务会空指；launcher 的池若有则不重建）→ `SetFlagsFromString("--expose-gc")`（终结器用例强制 GC）→ `NewDefaultPlatform` → `InitializePlatform` → `InitializeExternalStartupData(exe_dir)` → `Initialize` → `CreateParams{array_buffer_allocator, cpp_heap = CppHeap::Create(platform, {})}`（heap 的 unique_ptr 在 `Isolate::New` 后 release，isolate 接管，避免双释放）→ `TearDownTestSuite` 里 `Dispose`/`Dispose`/`DisposePlatform`。每用例一个 `Bench`：成员序 `Isolate::Scope → HandleScope → Context::New → Context::Scope → runner → plugin`，逆序析构恰好满足「Release 在 isolate 存活时」（析构体内 `plugin->Release()`，作用域成员在其后展开）。`HostService::Get().SetUi(nullptr)` 每个 Bench 一遍（二.8），测试全程无 UI 线程。

**插件加载（二.4）**：`WEB0_PLUGIN_DEMO` 环境变量优先，否则 `DIR_EXE/plugin/demo/libweb0_demo.dylib`；缺失时 `SetUp` 里整套 `GTEST_SKIP` 并打印构建命令。`PluginHost::Get().Load({绝对路径}, {})` 在 `SetUpTestSuite`、任何 PluginContext 之前。测试不删共享产物。

**用例清单（二.5，11 个）**：
- `SyncShapes`：add、swap 元组（数组出入）、midpoint 结构体（{x,y} 出入）、`fail()` → `Error` 且 message 原文、`boom()` panic → `Error: the plugin panicked`（unwind 构建；abort 构建会在入口崩，测试无法跳过——注释写明）。
- `AsyncLater`：`later(5)` Promise 挂起 → `TestSimpleTaskRunner` 泵到 settle → 结果 5 → `then` 的微任务在 settle 内已跑（`PollFuture` 的 `kRunMicrotasks`）。
- `ResourceShapes`：`constructor === undefined`；`count`/`bump` 纯函数与 `#[export] impl` 方法共享状态互读；`close(Take)` 后方法侧与函数侧都 `the resource is closed`。
- `BorrowReentry`：新导出 `reenter(&mut Counter, f)` 在持独占借用时经 `env.call` 重入 `bump` → 内层 `the resource is borrowed` 逐字上抛；外层写入生效、借用随调用归还。
- `ChannelRoundTrip`：`listen` 存通道返回 id≥1；`ping(3)` → `call_async` 后台完成回 isolate 线程，Promise=5、页面侧 `answer`=6；`emit_now(21)` 排队后 `forget_channel()` 关闭 → 泵后回调未跑且不崩（desc 恰 drop 一次的可观测口径：无二次运行 + Box 双 drop 即崩的反证 + channel_drops==1）。
- `ChannelClosedAfterContextClose`：第一个上下文关闭（通道随 `ChannelTable::Close` 注销）后，新上下文 `ping` 读插件静态残留 id → Promise 拒绝 `the channel is closed`。
- `CallsFailAfterClose`：留存的 `demo.add` 函数在新裸上下文调用 → `IsEmpty` + `the plugin context is gone`，不崩。
- `GcDropsWrappers`：先两次全量 GC 清掉前序用例遗留的 wrapper，再记基线、建 100 个实例、两次全量 GC → `counter_drops` 恰 +100；`ExternalMemoryAccounter::GetTotalAmountOfExternalAllocatedMemoryForTesting` 归零。
- `ThousandInstances`：1000 个实例循环（10 万留 bench）。
- `FastEntryHit`：见下。
- `EntriesRunOnIsolateThread`（二.6）：插件侧 `mark_thread()`（线程 id 的 FNV-1a 词，clippy 禁 `DefaultHasher`）后跑 add（同步）、`bump`（方法）、`listen`（注册），`last_thread_matches()` 断言；通道回调线程断言在 `ChannelRoundTrip`（回调内 `mark_thread`）。

**fast 命中判定的最终形式（0307 移交项）**：计数器在 plugin_example 内部（`heat`/`heat_slow`/`fail_at` 体内 `AtomicU64` 自增，`fast_calls`/`slow_calls`/`fail_calls` 导出读数，`reset_calls` 清零；`heat` 保持可快签名——计数只加在 Rust 函数体内，不影响 `fast_sig` 判定）。断言口径：`fast > 0`、`fast + slow == 10000`、`slow < fast`。注释写明理论：V8 只有一个入口可达 C 函数（优化点走 fast entry，未优化点走慢入口），`fast+slow==总次数` 恒真；本卡预期热循环完全优化即 `slow==0`（直接证据形态），若实机发现未优化帧也计慢，`slow<fast` 的口径仍然成立——比时间比可靠。对照：`heat_slow`（返回 String 强制慢路径）一万次恰 `slow_calls==10000`。异常传播：`drive()` 内两万次预热 `fail_at` 后 `reset_calls`，同一已优化调用点再调一次 → `fail_calls()==1` 且 message 原文（Turboshaft reducer 不回退慢入口，副作用恰一次）。`heat2` 用 2^60 的 BigInt 断言（<2^53 慢路径回 Number 会破 `===`）。`--turbo-fast-api-calls` 默认随 TurboFan，未显式设。

**构建接线（二.7，选「文档给出顺序」）**：不动 GN action。主控命令序列（build_key 以 `bun script/build.js` 输出为准，例 `161.0.8207.0-aarch64-apple-darwin-9b9d4e316b28`）：

```
bun script/pluginBuild.js --manifest-path crate/dev/plugin_example --out engine/out/<build_key>/plugin/demo
bun script/build.js web0:web0 web0:web0_plugin_v8_test
engine/out/<build_key>/web0_plugin_v8_test            # 直接跑，或 --single-process-tests 在调试器内
# 可选：--gtest_repeat=3 验证不泄漏；缺产物时退出码 0（全套 SKIP）
```

**Rust 侧（crate/dev/plugin_example/src/lib.rs）**：新增导出 `fast_calls`/`slow_calls`/`fail_calls`/`counter_drops`/`channel_drops`/`last_thread_matches`/`reset_calls`/`mark_thread`/`reenter`/`listen`/`forget_channel`/`ping`/`emit_now`，`Counter` 加 `impl Drop` 计数；`heat`/`heat2`/`add`/`swap`/`midpoint`/`fail`/`boom`/`later`/`make`/`count`/`bump`/`close` 保持 0309/0307 原形（`heat` 体内计数仍可快）。`cargo clippy -p web0_plugin_example --all-targets -- -D warnings` 干净，`cargo test -p web0_plugin_example` 通过（0 用例）。仓库既有的 tray/sysinfo 测试编译错误（缺 `fast_env_of`）为 0307 遗留、与本卡无关。

**移交/未做**：类型不符 deopt、关 TurboFan 只走慢入口（需 per-case flag 隔离）与四档基准计时归 0312；`embed/client/lifecycle.cc` 尚未落盘，未把它的 sources 条目加进 `web0_client`（加错路径会断 gn gen，主控按实际落点补）。
