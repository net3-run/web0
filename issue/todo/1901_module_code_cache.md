# 1901 启动脚本模块的 V8 code cache

目标包: `embed/client/host`, `embed/client`, `embed/BUILD.gn`
目标文件: `embed/client/host/module_loader.h`, `embed/client/host/module_loader.cc`, `embed/client/host/module_cache.h`, `embed/client/host/module_cache.cc`, `embed/client/host/runtime.cc`, `embed/BUILD.gn`
前置依赖: 1601, 1801

## 一、闭环目标

主脚本的 ES 模块在 `ModuleLoader::Load` 里每次进程启动都走 `v8::ScriptCompiler::CompileModule`：读源文件、解析、生成字节码。应用不改 `main.js` 与 `ui/` 时，这些模块在两次启动之间完全相同，编译结果是可复用的。本卡只给宿主 isolate 的 `app://localhost/` 模块加 V8 code cache：

1. 模块首次编译成功后，用 `v8::ScriptCompiler::CreateCodeCache(module->GetUnboundModuleScript())` 生成缓存，落到用户缓存目录。
2. 下一次启动，在 `ScriptCompiler::Source` 里带上 `ScriptCompiler::CachedData` 再 `CompileModule`，让 V8 反序列化而不是重新解析、编译。
3. 缓存按源内容哈希与构建键命名；源改了、V8 版本或构建键不符、文件截断或损坏、V8 判定 `rejected` 时，一律回退到正常编译，并在本次成功后重写缓存。

范围只有宿主 isolate 里由 `ModuleLoader::Load` 读取的 `app://localhost/` 模块。`web0:window`、`web0:app` 与插件模块是合成模块，不经过 `CompileModule`；`External`、`ModuleLoader::cache_`/`evaluating_` 这两张引用表、页面与插件 isolate 的模块加载都不动。没有新配置项，也不改变模块的求值、依赖与错误语义；缓存只是编译阶段的加速。

## 二、核心设计与规范要求

1. **缓存键与文件**
   - 键由三段组成：源字节的 SHA-1（`base::SHA1Hash`，十六进制）、`v8::ScriptCompiler::CachedDataVersionTag()`、构建键（客户端名与客户端版本）。源哈希保证内容变则键变；V8 tag 与构建键保证换引擎或换构建时不误用旧字节码。
   - 文件路径为 `<用户缓存目录>/web0/host-modules/<键>.bin`。用户缓存目录优先用 `base::PathService::Get(base::DIR_CACHE)`；Windows 没有 `DIR_CACHE`，回退到 `DIR_LOCAL_APP_DATA` 下的 `web0/Cache`。取不到目录时静默关闭缓存，只走编译，不报启动错误。
   - 文件头固定为：magic、格式版本、`CachedDataVersionTag()`、构建键长度与字节、源 SHA-1、payload 长度。任一字段与当前进程不符即视为未命中，不把 payload 交给 V8。
   - 单个模块的缓存上限设为 32 MiB；超过上限不读也不写。缓存目录在首次使用时后台清理一次：删除 30 天前未访问的 `*.bin`，单次最多 256 个，不在启动热路径上同步扫目录。

2. **读取与消费**
   - 读文件失败、头部不完整、payload 长度不符、`CachedData::CompatibilityCheck(isolate)` 不是 `kSuccess`，都按未命中处理。
   - 命中时构造 `new v8::ScriptCompiler::CachedData(bytes, len, CachedData::BufferOwned)`，交给 `ScriptCompiler::Source`；`Source` 接管所有权，`CompileModule` 之后不再单独释放。
   - `CompileModule` 之后检查 `source.GetCachedData()->rejected`：V8 拒绝缓存时本次仍已得到可用的模块，照常返回；但这份缓存不可信，本次成功后必须用新模块重写。
   - 没有缓存或未命中时保持现有路径：`Site::Read`、`String::NewFromUtf8`、`ScriptOrigin`、`CompileModule`。

3. **写入**
   - 只在编译成功且 `CreateCodeCache` 返回非空时写。`CreateCodeCache` 返回空表示该模块不可序列化，记一条 `VLOG(1)` 后跳过，不影响模块使用。
   - `CreateCodeCache` 在 isolate 线程上调用，把 `CachedData` 的字节与头部拷进 `std::vector<uint8_t>` 后投到 `base::ThreadPool` 写盘。先写同目录临时文件，再原子改名为 `<键>.bin`；写失败只记日志，不重试、不阻塞宿主线程。
   - 同键文件已存在时直接覆盖；不同源内容产生不同键，不复用旧文件。写入与读取都不持有 `ModuleLoader` 的锁，缓存对象由 `Runtime` 与 `ModuleLoader` 共享生命周期。

4. **接线与边界**
   - `Runtime::Start` 建一个 `ModuleCache`（缓存目录、构建键、统计计数），传给 `ModuleLoader`；`ModuleLoader::Reset` 之后不再接受新写入，`Runtime::Stop` 等已投递的写任务结束或丢弃，不触碰已销毁的 isolate。
   - `ModuleLoader` 只对 `app://localhost/` 的文件模块调用缓存；`LoadBuiltin`、`LoadPluginModule`、`SyntheticModuleOf` 与 `EvaluateSynthetic` 完全不经过缓存代码。
   - 页面、worker 与插件 isolate 的 V8 code cache 由 Blink/插件自己的加载路径负责，本卡不碰；`v8::External` 的携带方式与模块引用表保持原样。
   - 统计只用于测试与基准：命中、未命中、拒绝、写入四个计数，`--test` 或 `VLOG(1)` 输出一行汇总；不新增公开 API，不进 `web0_plugin.h`。

## 三、测试

- `ModuleCache` 单测：头部序列化与反序列化；源哈希变、V8 tag 变、构建键变、payload 截断、magic 错、长度越界各自判未命中；32 MiB 上限；临时文件改名后旧文件不残留半截内容。
- `ModuleLoader` 单测（`web0_host_test` 或新增 `web0_module_cache_test`）：同一源第二次加载命中且 `rejected == false`；篡改 payload 使 V8 拒绝时仍能编译出模块并重写缓存；删除缓存目录后全部未命中且模块行为不变；合成模块（`web0:window`/`web0:app`/插件模块）不产生缓存文件。
- 端到端：`/tmp/web0_1901` 放一个入口加至少 30 个 `app://localhost/` 模块的夹具。第一次启动（空缓存）写满缓存；第二次启动全部命中；改其中一个模块后只有它未命中，其余命中；删缓存目录后全部未命中且退出码与日志不变。
- 并发：两个进程同时使用同一缓存目录启动，不出现损坏文件；同进程多个模块并行写不互相覆盖。
- 现有 `web0_host_test` 与 `web0_client_test` 全过，确认没有缓存时行为逐字不变。

## 四、相对参考路径

- `embed/client/host/module_loader.h`
- `embed/client/host/module_loader.cc`
- `embed/client/host/runtime.cc`
- `embed/client/site.h`
- `embed/include/web0_site.h`
- `engine/src/v8/include/v8-script.h`（`CreateCodeCache(Local<UnboundModuleScript>)`、`CachedData`、`CompatibilityCheck`、`CachedDataVersionTag`）
- `engine/src/base/base_paths_posix.h`（`DIR_CACHE`）
- `engine/src/base/base_paths_win.h`（`DIR_LOCAL_APP_DATA`）
- `engine/src/base/hash/sha1.h`
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- 冷启动对比：在同一夹具上各跑 10 次「空缓存首次启动」与「缓存命中启动」，记录墙钟时间的 P50 与 P99；命中启动的 P50 必须低于首次启动，P99 不得回退超过 5%。数字写进实现记录，没有下降则不合并。
- 缓存命中率：未改动源时第二次启动的模块命中率为 100%（命中数 / 文件模块总数）；改一个模块后为 `(N-1)/N`；损坏或版本不符的条目计为未命中并回退编译，不导致启动失败。
- `bun script/build.js web0:web0_client web0:web0_host_test` 后运行对应测试；新增缓存单测全过。
- 执行 `./test.sh` 与 `./sh/clippy.sh`，两者 0 失败。

### 甄别记录（2026-12-13）

- **这是对原 1901-1904 的替代。** 原四张卡要把 `config.cc`、`host_channel.cc`、`grant_table.cc`、`builtin.cc`、`lifecycle.cc`、`host_service.cc`、`plugin_host.cc` 的纯状态机与注册层迁进 `embed/rust/core`；甄别结论是收益为负：P17 刚把窗口 ask、消息通道、订阅与预算收成单一 C++ 状态机，P18 刚删掉 ABI 兼容分支并把 18 个窗口入口收成 `window_op`，再把这些状态表搬到 Rust 会把刚收口的结构重新拆开。
- 原四张卡各自的关键前提也不成立：`host_service.cc` 的取消/投递/预算依赖 `base::SequencedTaskRunner`、`OnceClosure` 与 C++ 回调所有权，不是纯数据；`plugin_host.cc` 持有 `v8::CFunction`、`base::NativeLibrary` 与重入式注册表；`builtin.cc` 的导出表已在编译期校验；`lifecycle.cc` 是事件投递与 ask 表；`host_channel.cc` 的编解码只是一层薄字节处理。逐操作跨 FFI 会进入热路径，收益为负。
- 替代方向只保留可度量、不推翻结构的一项：宿主 isolate 的模块编译缓存。它不新增跨语言边界，不改 ABI，不改页面/插件侧，失败时天然回退到现有编译路径。
- **核实**：`embed/client/host/module_loader.cc` 当前只有 `cache_` 这张进程内 `v8::Module` 表，没有 `CreateCodeCache`、`CachedData`、`CompatibilityCheck` 或任何磁盘缓存；`v8::ScriptCompiler::CreateCodeCache(Local<UnboundModuleScript>)` 在 `engine/src/v8/include/v8-script.h` 可用。`Runtime::Start` 构造 `ModuleLoader`，是缓存目录与统计的接线点。
- **核实**：`base::DIR_CACHE` 在 POSIX、macOS、iOS、Android 存在，Windows 的 `base_paths_win.h` 没有该键，需回退 `DIR_LOCAL_APP_DATA`；`base::SHA1Hash` 在 `base/hash/sha1.h`，不需要引入新的第三方哈希依赖。
- **依赖**：1601（宿主 isolate、`ModuleLoader` 与 `Runtime`）已归档；1801（`embed/rust/core` 合并）已归档，但本卡不改 Rust core，只要求该合并完成后的构建边界稳定。原 1902/1903/1904 及它们的依赖链全部撤销，不再有 `embed/rust/core` 的 FFI 状态机迁移。
- **不做**：不做页面/插件 isolate 的 code cache，不做 V8 snapshot（2001 的另一条路径），不做跨进程共享缓存，不做缓存加密或签名；用户缓存目录是用户可写的本地加速数据，损坏时只能回退。
