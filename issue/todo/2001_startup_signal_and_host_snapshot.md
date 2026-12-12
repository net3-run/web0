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
   - 运行期创建 `Web0Host` isolate 时直接传入该快照（无 JIT 平台如 iOS 自动跳过或使用对应无 JIT 快照），避免每次冷启动重复编译宿主内置 JS 引导代码。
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

- `prewarm.cc` 中零 `5ms` 定时器轮询逻辑，改为事件唤醒。
- `Web0Host` isolate 使用预构建 V8 Snapshot 启动，主脚本冷启动延迟显著下降并记入基准。
- 执行 `./test.sh` 与 `bun patch.js --check` 全绿。
