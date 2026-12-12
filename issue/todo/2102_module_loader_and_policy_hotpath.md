# 2102 ModuleLoader 扁平化去重解析与 Policy/PluginLoader 热路径零多余分配

目标包: `embed/client`, `embed/rust/core`
目标文件: `embed/client/host/module_loader.h`, `embed/client/host/module_loader.cc`, `embed/client/policy.cc`, `embed/client/browser/plugin_loader.cc`
前置依赖: 1805

## 一、闭环目标

消除 `Web0Host` 模块加载器与浏览器侧策略/插件模块加载热路径中的红黑树查找、线性擦除、重复 URL 往返转换以及多余堆字符串分配：

1. **`ModuleLoader` 红黑树与线性 `pending_` 擦除**：`module_loader.h`（L109–113）使用两张 `std::map<std::string, ...>`（`cache_`、`evaluating_`）外加裸指针数组 `std::vector<ImportState*> pending_`，每次动态导入完成时 `Forget()`（`module_loader.cc:106`）执行 $O(N)$ `std::erase(pending_, state)` 并手写 `new`/`delete`。
2. **`ResolveUrl` 两次无意义 `GURL ↔ v8::String` 往返**：`module_loader.cc`（L259–290、L307–320）中 `ResolveUrl` 把 `v8::String` 转成 `std::string` → `GURL` → `url.spec()` → `v8::String`，紧接着 `Resolve()`（L290）与 `Import()`（L314）立刻把该 `v8::String` 再次转回 `std::string` → `GURL`。
3. **`EvaluateSynthetic` 重复查表与临时包装对象**：`module_loader.cc`（L181–244）再次调用 `GetResourceName()` 构造 `std::string` 并重跑 `FindBuiltin()`，且先构造完整 JS 对象再逐个 `object->Get()` 拷贝导出。
4. **`Policy::IsModuleAllowed` 与 `PluginLoader::Start` 重复堆分配**：`policy.cc`（L183–189）每次校验构造两个临时 `std::string` 拼接 `"plugin:" + module`；`plugin_loader.cc`（L92–116）对同一请求最多两次调用 `request.request_initiator->Serialize()` 生成堆字符串。

## 二、核心设计与规范要求

1. **`ModuleLoader` 扁平化与唯一所有权**
   - 将 `cache_` 与 `evaluating_` 替换为 `absl::flat_hash_map<std::string, ...>`（支持异构 `std::string_view` 查找）。
   - `evaluating_` 直接持有 `std::unique_ptr<ImportState>`，彻底删除冗余的 `pending_` 向量与裸 `new`/`delete`，`Forget()` 降为 $O(1)$ `evaluating_.erase(key)`。
2. **消除 `ResolveUrl` 往返转换**
   - `ResolveUrl` 返回 `std::optional<GURL>`（跳过中间 `v8::String` 构造与二次 `GURL` 解析），`Resolve()` 与 `Import()` 直接将 `GURL` 传入 `Load()` / `ImportAt()`。
   - `EvaluateSynthetic` 直接从缓存元信息分派内建/插件绑定，避免重复 `FindBuiltin` 查找。
3. **`Policy` 与 `PluginLoader` 零多余字符串分配**
   - `embed/client/policy.cc:183-189` 使用栈缓冲（如 `char buf[128]` 拼接 `"plugin:"`，超长再退堆）或在 `embed/rust/core` 暴露专用 `web0_policy_allows_plugin(policy, site, module)` FFI，消除热路径双次 `std::string` 堆分配。
   - `embed/client/browser/plugin_loader.cc:92-116` 复用单次 `request_initiator` 校验结果，直接传递 `url::Origin` 而非重复 `Serialize()` 构造临时 `std::string`。

## 三、测试

- `embed/client/host/runtime_test.cc` 覆盖静态/动态 `import`、自引用循环导入、`web0:` 内建与插件模块导入及中途 `Reset()` 清理，确认无内存泄漏与行为回归。
- `policy` 与 `plugin_loader` 单测覆盖信任来源放行、非信任来源拒绝与 `plugin:` 规则匹配。

## 四、相对参考路径

- `embed/client/host/module_loader.h`
- `embed/client/host/module_loader.cc`
- `embed/client/policy.cc`
- `embed/client/browser/plugin_loader.cc`

## 五、验收标准与执行命令

- `module_loader.h` 中不再出现 `std::map` 与 `pending_` 裸指针向量。
- `ResolveUrl` 不再产生中间 `v8::String` 与二次 `GURL` 构造。
- `policy.cc` 与 `plugin_loader.cc` 无重复 `Serialize()` 与无意义双次 `std::string` 拼接。
- 执行 `./test.sh` 与对应 C++ 单测全绿。
