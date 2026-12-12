# 1709 测试夹具、GN 目标与表驱动文档

目标包: embed, web0_plugin
目标文件: ./embed/plugin/test_support.h, ./embed/plugin/test_support.cc, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/lifecycle_test.cc, ./embed/plugin/v8_test.cc, ./embed/client/host/runtime_test.cc, ./embed/client/test/v8_env.h, ./embed/client/test/v8_env.cc, ./crate/sdk/plugin_test_host/Cargo.toml, ./crate/sdk/plugin_test_host/src/lib.rs, ./crate/sdk/plugin/tests/value.rs, ./crate/sdk/plugin/tests/fn_li.rs, ./app/sysinfo/tests/bind.rs, ./embed/BUILD.gn, ./script/builtinDoc.js, ./README.md, ./doc/builtin.md
前置依赖: 1701, 1703, 1704, 1706, 1707

## 一、闭环目标

测试基础设施只写一次：C++ 的 `FakeHostUi`、context 注册、事件/消息探针、raw event 转换进 `plugin/test_support`；V8 platform/isolate 初始化进 `client/test/v8_env`；Rust 的 fake host 进 `plugin_test_host`。GN 把 `client_core`、`host_runtime` 抽成 source_set，测试不再重复编译 `config/policy/site/cap/lifecycle/runtime/module_loader`。内置表加 `doc`/`args`，文档与表由 `script/builtinDoc.js` 对齐检查，README 的 `web0:window`/`web0:app` 两节不再手写漂移。

## 二、核心设计与规范要求

1. `embed/plugin/test_support.h/.cc`：
   - `FakeHostUi`：`base::TestSimpleTaskRunner`、`PostToUi`/`PostDelayedToUi`、`sent` 消息计数、`NumPendingTasks()`；`BlockingHostUi` 继承它做阻塞用例。
   - `HostServiceTest`：构造 `SetUi(&ui)`，析构 `SetUi(nullptr)`；`RegisterPage(token, origin, runner)`、`RegisterHost()`、`RegisterWorker(origin)` 返回 context id；`RawEventOf(HostEvent)` 生成 `web0_pl_event_t`；`DropCallback` 探针。
   - `CapFixture`/`ContextFixture`/`MsgFixture` 删除，测试用例直接用 `HostServiceTest` 的 `page`/`host`/`worker` 成员；`plugin_host_test.cc` 里散落的 `SetUi`/`RegisterContext`（`:1312`、`:1648` 等）改夹具。
2. `embed/client/test/v8_env.h/.cc`：`V8Env` 类封装 `v8::V8::InitializePlatform`/`InitializeExternalStartupDataFromFile`/`Initialize`/`Isolate::New`/`Dispose`/`DisposePlatform`，`v8_test.cc` 与 `runtime_test.cc` 共用；删除两处各自 `SetFlagsFromString`/snapshot 路径/teardown。`v8_test` 的 `--expose-gc` 与 `runtime_test` 的 `--no-freeze-flags-after-init` 作为 `V8Env::Options` 字段。
3. `crate/sdk/plugin_test_host`：dev 依赖 crate（workspace member），提供 fake `sys::Host` 表、call slot、window op、event/msg 通道、`Env` 构造；`value.rs`、`fn_li.rs`、`app/sysinfo/tests/bind.rs` 的 fake host 删除，改 `use web0_plugin_test_host::*`。它不进发布包，`plugin` 的 `[dev-dependencies]` 加路径依赖；`app/sysinfo` 的 dev-dependencies 同理。
4. `embed/BUILD.gn`：
   - `source_set("client_core")`：`client/config.cc/h`、`client/policy.cc/h`、`client/site.cc/h`、`client/cap.cc/h`、`client/lifecycle.cc/h`、`client/security.cc/h`（以及 `plugin_platform.cc` 需要的部分）；`web0_client` 的 sources 去掉这些，`public_deps` 加 `:client_core`。
   - `source_set("host_runtime")`：`client/host/module_loader.cc/h`、`runtime.cc/h`、`prewarm.cc/h`、`host_thread.cc/h`；`web0_client` 与 `web0_host_test` 都依赖它。
   - 测试目标 `web0_client_test`/`web0_plugin_host_test`/`web0_host_test`/`web0_plugin_v8_test` 去掉重复 sources，改 deps `:client_core`/`:host_runtime`/`:plugin_context`；`web0_plugin_v8_test` 删 `test_policy`（1704 已做）。
   - 1704/1705 的新文件（`plugin_platform.cc`、`grant_table.cc`、`loader_support.cc`、`host_channel.cc`）进对应 target；`plugin_context` 的 `check_includes` 打开，`gn check` 通过。
5. 表驱动文档：`BuiltinExport` 加 `const char* doc` 与 `const char* args`（或 `std::string_view`），每个导出写一行说明与参数序；`BuiltinModule` 加 `const char* doc`。`script/builtinDoc.js` 从 `builtin.cc` 的表（严格行格式）生成 `doc/builtin.md` 的 `web0:window`/`web0:app` 两节，并检查 `README.md` 的对应小节逐名一致；`tool/builtinDocCheck.js`（或并进 `featureMatrixCheck` 的一个检查）在 CI 里跑，缺名/多名/参数不一致都报错。`plugin_host_test` 断言每个导出 `doc`/`args` 非空、`args` 是合法标识符列表、参数序与 `BuiltinCall` 的读取顺序一致。
6. 删除清单：`plugin_host_test.cc` 的 `CapFixture`/`ContextFixture`/`MsgFixture`/`BlockingHostUi` 本地定义；四份 `web0_pl_event_t` 转换（`DeliverClosePrevent`/`DeliverToCallback`/`RecordDeliver`/`PluginContext::DeliverEvent`）合并为 `RawEventOf`；`v8_test.cc` 与 `runtime_test.cc` 的重复 V8 初始化；Rust 三套 fake host；`BUILD.gn` 的重复 sources。
7. 不新增功能测试：P17 不补 `app/sysinfo` 的 API 改版，也不补 SDK host 消息通道；`plugin_test_host` 只覆盖现有 ABI。

## 三、测试

- C++：`web0_plugin_host_test`、`web0_client_test`、`web0_host_test`、`web0_plugin_v8_test` 全绿；`web0_plugin_host_test` 的用例数不减少（夹具只换实现）；新增 `doc`/`args` 断言。
- Rust：`cargo test -p web0_plugin -p web0_plugin_sys -p web0_app_sysinfo`；`plugin_test_host` 自身 `cargo test -p web0_plugin_test_host`。
- 文档：`bun script/builtinDoc.js --check` 与 `bun tool/builtinDocCheck.js` 0 错误；`README.md` 的两个小节与表逐名一致。
- 构建：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_client_test web0:web0_host_test web0:web0_plugin_v8_test`；`./test.sh`；`./sh/clippy.sh`；`gn check //web0:web0_client` 与所有测试目标通过。

## 四、相对参考路径

- `./embed/BUILD.gn`
- `./embed/plugin/plugin_host_test.cc`
- `./embed/plugin/v8_test.cc`
- `./embed/client/host/runtime_test.cc`
- `./engine/src/base/test/run_all_unittests.cc`
- `./engine/src/testing/gtest/include/gtest/gtest.h`

## 五、验收标准与执行命令

- `test_support`/`v8_env`/`plugin_test_host` 建立，三套夹具与两套 V8 初始化、三套 Rust fake host 删除。
- `client_core`/`host_runtime` source_set 建立，测试不再重复编译；`gn check` 打开且通过。
- `BuiltinExport.doc/args` 与 `doc/builtin.md`/`README.md` 对齐检查在 CI 通过。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_client_test web0:web0_host_test web0:web0_plugin_v8_test`、`./test.sh`、`./sh/clippy.sh`、`cargo test -p web0_plugin -p web0_plugin_sys -p web0_app_sysinfo`、`bun script/builtinDoc.js --check`、`bun tool/builtinDocCheck.js`。

### 甄别记录

- 核验成立：`plugin_host_test.cc` 的 `FakeHostUi`（`:788`）、`CapFixture`（`:1031`）、`ContextFixture`（`:1068`）、`MsgFixture`（`:1135`）、`BlockingHostUi`（`:1294`）各写一套 `SetUi`/`RegisterContext`；`DeliverClosePrevent`（`:958`）、`DeliverToCallback`（`:982`）、`RecordDeliver`（`:1022`）与 `PluginContext::DeliverEvent` 都手拼 `web0_pl_event_t`。
- 核验成立：`v8_test.cc:197-234` 与 `runtime_test.cc:68-70` 各初始化一次 V8；Rust `value.rs`/`fn_li.rs`/`app/sysinfo/tests` 各有 fake host；`BUILD.gn` 的 `web0_client` 与三个测试重复列 `config/policy/site/cap/lifecycle/runtime/module_loader`。
- 改写：审计说“事件→`web0_pl_event_t` 四份 → `RawEventOf`”，这四份里三份在测试、一份在 `PluginContext::DeliverEvent`；`RawEventOf` 只能覆盖测试侧，`PluginContext` 的那份在 1703 随 `BuiltinEvent` 统一后再复用它，本卡不强行把 `PluginContext` 改成 include 测试头。
- 改写：审计说“test_policy 八桩 → 依赖收窄后删”，删除动作在 1704；本卡只保证 `web0_plugin_v8_test` 不再需要它，不重复删。
- 删改：`app/sysinfo` 的 fake host 与 DTO 重复属实，但 1708 已判定不并入 P17；本卡只把它换成 `plugin_test_host`，不改 `CpuBuf`/`AllBuf` 设计。
