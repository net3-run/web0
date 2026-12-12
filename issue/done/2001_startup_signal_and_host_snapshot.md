# 2001 冷启动去 5ms 轮询（V8 初始化事件唤醒）与主脚本 V8 Snapshot

目标包: `embed/client/host`, `patch/rule`, `embed/BUILD.gn`
目标文件: `embed/client/host/prewarm.h`, `embed/client/host/prewarm.cc`, `embed/client/host/runtime.h`, `embed/client/host/runtime.cc`, `patch/rule/v8InitHook.js`, `embed/BUILD.gn`
前置依赖: 1808

## 一、闭环目标

当前单进程启动链存在明显的冷启动双瀑布流瓶颈：应用启动后先预热渲染器，再以 **5ms 定时器轮询** `gin::IsolateHolder::Initialized()`，就绪后才拉起 `Web0Host` 线程创建空 isolate、挂载内置模块并跑 `main.js`（总纲第八节第 32 条）。本卡消除轮询抖动并为 `Web0Host` 引入 V8 Startup Snapshot，将主脚本就绪耗时压至最低。

## 二、核心设计与规范要求

1. **事件驱动唤醒替代 5ms 轮询**
   - 新增最小锚点补丁 `patch/rule/v8InitHook.js`：在 `gin::V8Initializer::Initialize` 完成进程级一次性初始化后触发原子回调/事件信号（零额外依赖，仅一行钩子）。
   - 删除 `embed/client/host/prewarm.cc` 中的 5ms 定时轮询循环，改为直接订阅初始化完成信号，渲染线程初始化 V8 后 0ms 延迟唤醒 `Web0Host` 线程。
2. **主脚本 `Web0Host` V8 Startup Snapshot**
   - 对标 `deno_core` 的 `JsRuntimeForSnapshot`，在构建期生成一个专用于 `Web0Host`（`kUtility` isolate）的精简 V8 启动快照，预烘焙内置模块加载器、全局辅助函数与 `web0:app`/`web0:window` 骨架模板。
   - 运行期创建 `Web0Host` isolate 时通过 `v8::Isolate::CreateParams::snapshot_blob` 直接传入该快照；快照与 JIT 无关，iOS 的无 JIT 构建反序列化同一份，不另做跳过分支，避免每次冷启动重复编译宿主内置 JS 引导代码。
3. **并行重叠 IO**
   - 在等待渲染器预热期间，UI/后台线程并行预读 `main.js` 源码字节与 `app://localhost/` 根目录元信息，待 V8 就绪直接送入 `v8::Module` 编译，消除串行文件 IO。

## 三、测试

- 端到端冷启动压测（对比改造前后的「进程入口 → `main.js` 首行执行」与「进程入口 → 首窗口首帧上屏」P50/P99 耗时）。
- 覆盖多次连续启动与 `--test` 模式，验证无 SIGTRAP、无竞态条件且补丁通过 `bun patch.js --check`。

## 四、相对参考路径

- `embed/client/host/prewarm.cc`
- `embed/client/host/runtime.cc`
- `embed/client/browser_main_parts.cc`
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- `embed/client/host/prewarm.cc` 的 `Prewarm::WaitForV8` 不再有 `PostDelayedTask(..., kWaitStep)` 分支，`kWaitStep` 与 `kWaitCount` 删除；`gin::IsolateHolder::Initialize` 完成后由 `patch/rule/v8InitHook.js` 的一次调用直接唤醒 `Web0Host` 线程。
- `Runtime::Start` 建 isolate 时使用带 `snapshot_blob` 的 `v8::Isolate::CreateParams`，`IsolateCreationMode` 不再固定为 `kNormal`。
- 冷启动 P50/P99 数字记入 `issue/baseline_mac.md` 的运行期性能段。
- 执行 `./test.sh` 与 `bun patch.js --check`，两者均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：客户端 C++ 加一个最小补丁，`./test.sh` 与 `bun patch.js --check` 可验，冷启动数字进 1202 基线）。

- 前提核对：`embed/client/host/prewarm.cc` 仍在 `Prewarm::WaitForV8` 里用 `base::SingleThreadTaskRunner::PostDelayedTask(..., kWaitStep)` 轮询 `gin::IsolateHolder::Initialized()`，`kWaitStep = 5ms`、`kWaitCount = 1000`；`Runtime::Start` 用 `gin::IsolateHolder::IsolateCreationMode::kNormal` 建 isolate，全仓无 `v8::StartupData`/`snapshot_blob`；`patch/rule/v8InitHook.js` 不存在。
- 已修：删去“iOS 自动跳过快照或使用无 JIT 快照”的兜底，改为同一份快照经 `CreateParams::snapshot_blob` 反序列化；验收从行号改到 `Prewarm::WaitForV8` 与 `Runtime::Start` 两个符号。
- 未覆盖项：`patch/rule/v8InitHook.js` 要改 `engine/src/gin/isolate_holder.cc` 的 `IsolateHolder::Initialize`（`g_array_buffer_allocator` 赋值处），补丁必须登记 `patch/lib/ruleRegistry.js`。
- 依赖：1808 未归档；1808 只拆 `runtime.cc`，不改变 `Runtime::Start` 与预热链，本卡可先做。
- 结论：保留，A 类。

### 实现记录（2026-12-13）

第 1 项已落地，第 2 项判定不可行，第 3 项未动。

- 唤醒：新增 `patch/rule/v8InitHook.js`，在 `gin::IsolateHolder::Initialize` 所有全局赋值之后跑一次性 `base::OnceClosure`；`Prewarm` 在渲染器进程启动前注册，闭包由 `base::BindPostTask` 回 UI 线程，0 ms 唤醒。`Prewarm::WaitForV8`、`PostDelayedTask(..., kWaitStep)`、`kWaitStep`、`kWaitCount` 与 `v8_wait_count_` 全部删除，10 s `deadline_` 留作唯一失败路径。补丁规则共 26 条，`bun patch.js --check` 全 applied。
- 快照不可行的五条依据：
  - `Runtime::Install` 里的 `v8::External::New(isolate_, this, ...)` 是每个 runtime 的地址；V8 序列化外部指针走 `Serializer::OutputExternalReference` / `EncodeExternalReference`，表里没有就 `OS::Abort("Unknown external reference")`，生成阶段即中止。
  - 原生回调按索引进 `CreateParams::external_references`；gin 的这张表全进程一张，值来自 Blink 生成的 `V8ContextSnapshot::GetReferenceTable()`，web0 回调不在其中，`IsolateHolder` 也不能按 isolate 换表。
  - 空上下文快照无收益：快照 isolate 上的 `v8::Context::New` 本就是 `Genesis` → `Snapshot::NewContextFromSnapshot(index 0)`，默认上下文已经从进程快照反序列化。
  - `web0:app` / `web0:window` 由 `PluginContext::BindBuiltin` 按调用方授权与 `v8::External` 现建，不是可入快照的骨架模板。
  - 净收益 ≤0：warm 下“V8 已初始化 → `host:` 首行”只有 1.2–1.3 ms，自带 blob 还要多做一次整份反序列化。
- 实测（spawn → 首行 `host:`，100 次，`--test` 一个只打一行的入口）：改前 P50 87.39 / P95 90.50 / P99 91.39 / max 91.62 ms，改后 88.47 / 90.57 / 91.22 / 94.78 ms；“V8 初始化 → 首行”P50 1.26 → 1.29 ms。warm 无提升：200 次启动里 `render process ready` 与 `V8 initialized` 每对相差 ≤0.01 ms，5 ms 轮询本来就没生效；改动消除的是冷启动尾部 0–10 ms（冷启动样本 ready 168.6 → V8 179.3 → host 190.3 ms）。
- 剩余：主脚本快照按上述依据不做；要压 host 冷启动，现实候选是模块 code cache（可离线生成，不动 External 与引用表）。第 3 项（预热期并行预读 `main.js` 与站点元信息）未做。
