# 1904 将 plugin_host.cc 插件加载、校验与描述符注册表迁移至 Rust

目标包: `embed/rust/core`, `embed/plugin`, `crate/sdk/plugin_sys`, `embed/BUILD.gn`
目标文件: `embed/rust/core/src/plugin_registry.rs`, `embed/plugin/plugin_host.h`, `embed/plugin/plugin_host.cc`, `embed/BUILD.gn`
前置依赖: 1801, 1802, 1902

## 一、闭环目标

`embed/plugin/plugin_host.cc`（464 行）同样零 V8/Chromium UI 依赖，负责插件模块名校验、动态库加载、调用 `web0_plugin_main` 握手、校验 `FnDesc`/`ObjDesc`/方法描述符以及维护全局插件注册表。本卡将其迁入 `embed/rust/core/src/plugin_registry.rs`，与 `web0_plugin_sys` 共享同一份 ABI 类型定义，并用 $O(1)$ 扁平哈希表替代当前 6 张 `std::map`/`std::set`。

## 二、核心设计与规范要求

1. **共享 `web0_plugin_sys` 的单一 ABI 描述符校验**
   - 在 Rust 中直接按 `web0_plugin_sys::{Host, Plugin, FnDesc, ObjDesc}` 执行握手校验（`abi_version` 精确匹配、模块名合法性、重复导出名/重复方法名检测），消除 C++ 与 Rust 两端重复维护描述符校验规则的问题。
2. **动态库加载与只读扁平索引**
   - 统一封装各平台动态库加载（`dlopen`/`LoadLibrary`）与 `web0_plugin_main` 符号解析；注册完成后将函数表、对象表、方法表固化为紧凑 `Vec` + `HashMap` $O(1)$ 索引，取代 `plugin_host.h` 中的 6 张 `std::map`/`std::set`。
   - 对 `PluginContext`（C++ V8 绑定层）提供只读切片查询接口（按模块名取 `Plugin` 视图、按 `type_id` 取方法列表与 `ObjDesc`），V8 侧仅保留 `FastCall` 的 `v8::CFunction` 惰性构建。
3. **清理冗余兼容逻辑**
   - 不保留旧版 `FnDesc` 可选尾字段探测，不保留重复加载静默吞错分支。

## 三、测试

- 在 `embed/rust/core` 中覆盖模块名合法性、ABI 版本不匹配拒绝、重复函数/方法名冲突检测与多插件并发查询单测。
- 运行 `embed/plugin/plugin_host_test.cc` 与示例插件加载测试，验证动态加载、绑定与方法调用全绿。

## 四、相对参考路径

- `embed/plugin/plugin_host.cc`
- `embed/plugin/plugin_host.h`
- `crate/sdk/plugin_sys/src/lib.rs`
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- `embed/plugin/plugin_host.cc` 缩减为 <80 行 C++ 薄封装（仅转发到 Rust 注册表），不再包含 6 张 `std::map`/`std::set` 与手写描述符校验。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
