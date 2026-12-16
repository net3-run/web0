# 2102 ModuleLoader 扁平化去重解析与 Policy/PluginLoader 热路径零多余分配

目标包: `embed/client`, `embed/rust/core`
目标文件: `embed/client/host/module_loader.h`, `embed/client/host/module_loader.cc`, `embed/client/policy.cc`, `embed/client/browser/plugin_loader.cc`
前置依赖: 1805, 1808

## 一、闭环目标

消除 `Web0Host` 模块加载器与浏览器侧策略/插件模块加载热路径的红黑树、线性擦除、重复 URL 往返与多余堆字符串：

1. `ModuleLoader` 的 `cache_`/`evaluating_` 是 `std::map<std::string, ..., std::less<>>`，`pending_` 是裸 `ImportState*` 向量；`Forget` 用 `std::erase(pending_, state)` 线性搬移，`Reset` 手写 `delete`。
2. `ResolveUrl` 把 `v8::String` 转 `std::string` → `GURL` → `url.spec()` → `v8::String`，`Resolve`/`Import` 又转回 `std::string` → `GURL`。
3. `EvaluateSynthetic` 重新 `GetResourceName()` 构造 `std::string` 并再跑 `FindBuiltin()`。
4. `Policy::IsModuleAllowed` 每次 `std::string(kModule) + std::string(module)`；`PluginLoader` 对同一请求最多两次 `request_initiator->Serialize()`。

## 二、核心设计与规范要求

1. **`ModuleLoader` 扁平化与唯一所有权**
   - `cache_`/`evaluating_` 改 `absl::flat_hash_map<std::string, ..., absl::Hash<std::string>, std::equal_to<>>`（支持 `std::string_view` 异构查找）；`evaluating_` 直接持有 `std::unique_ptr<ImportState>`，删除 `pending_` 与裸 `new`/`delete`，`Forget` 降为 `evaluating_.erase(key)`。
2. **`ResolveUrl` 返回 `std::optional<GURL>`**
   - `ResolveUrl` 内部只做一次 `GURL` 解析，`Resolve()`/`Import()` 把 `GURL` 直接传给 `Load()`/`ImportAt()`；`kBuiltinPrefix` 的分支返回 `GURL` 或单独的 `std::string` 视图，不再经 `v8::String` 中转。
   - `EvaluateSynthetic` 从 `ImportState`/缓存元信息直接分派内建或插件绑定，删除第二次 `FindBuiltin`。
3. **`Policy` 与 `PluginLoader` 零多余分配**
   - `Policy::IsModuleAllowed` 在栈上拼 `"plugin:" + module`（`absl::StrCat` 或 `char buf[kMaxModulePath]`），或由 `embed/rust/core` 暴露 `web0_policy_allows_plugin(raw, site, module_view)` FFI，避免每次构造两个 `std::string`。
   - `PluginLoader` 把 `request_initiator` 的 `url::Origin` 校验结果只算一次，`IsTrustedOrigin`/`IsModuleAllowed` 传 `url::Origin` 而不是重复 `Serialize()`。

## 三、测试

- `embed/client/host/runtime_test.cc`：静态/动态 `import`、自引用循环、`web0:` 内建与插件模块、中途 `Reset()`，无泄漏与行为回归。
- `policy`/`plugin_loader` 单测：信任来源放行、非信任拒绝、`plugin:` 规则匹配。

## 四、相对参考路径

- `embed/client/host/module_loader.h`
- `embed/client/host/module_loader.cc`
- `embed/client/policy.cc`
- `embed/client/browser/plugin_loader.cc`
- `engine/src/third_party/abseil-cpp/absl/container/flat_hash_map.h`

## 五、验收标准与执行命令

- `module_loader.h` 不再有 `std::map`、`std::vector<ImportState*>`；`Forget` 是 `evaluating_.erase`。
- `ResolveUrl` 返回 `std::optional<GURL>`，不再构造中间 `v8::String` 与二次 `GURL`。
- `policy.cc`/`plugin_loader.cc` 无重复 `Serialize()`，无每次调用的两个 `std::string` 拼接。
- 执行 `./test.sh`、`./sh/clippy.sh` 与 GN 目标 `web0_host_test`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：客户端 C++ 单测与 `./test.sh` 可验，不需要全量重编）。

- 前提核对：`module_loader.h` 仍有 `std::map<std::string, v8::Global<v8::Module>, std::less<>> cache_`、`std::map<std::string, ImportState*, std::less<>> evaluating_`、`std::vector<ImportState*> pending_`；`Forget` 仍是 `std::erase(pending_, state)` + `delete`。`ResolveUrl` 仍 `TextOf` → `GURL` → `StringOf`，`Resolve`/`Import` 再 `GURL(TextOf(...))`。`EvaluateSynthetic` 仍 `GetResourceName` + `FindBuiltin`。`Policy::IsModuleAllowed` 仍 `std::string(kModule) + std::string(module)`；`plugin_loader.cc` 在 builtin 与 plugin 两个分支各调一次 `request_initiator->Serialize()`。
- 已修：行号（`module_loader.h:109-113`、`module_loader.cc:106/259-290/307-320/181-244`、`policy.cc:183-189`、`plugin_loader.cc:92-116`）改为 `ModuleLoader::Forget`/`ResolveUrl`/`EvaluateSynthetic`/`Policy::IsModuleAllowed`/`PluginLoader` 符号；“栈缓冲超长再退堆”的兜底改为 `absl::StrCat`/固定上限，不留双路径。
- 排序：1808 已把 `module_loader.h` 从目标文件移除，让给本卡；本卡在 1808 的 `runtime.h`/`runtime.cc` 拆分之后做，避免 `runtime` 侧调用点漂移；1805 只管 `embed/plugin` 容器，不冲突。
- 与 P19 重叠：1904 迁 `plugin_host.cc` 注册表，不改 `ResolveUrl`/`Policy`；本卡的 `web0_policy_allows_plugin` 依赖 1902 的 policy 落点，若 1902 先做则直接复用。
- 结论：保留，A 类。
