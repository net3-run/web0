# 1904 将 plugin_host 的 ABI 描述符校验迁至 Rust（注册表与 V8 绑定保留 C++）

目标包: `embed/rust/core`, `embed/plugin`, `crate/sdk/plugin_sys`, `embed/BUILD.gn`
目标文件: `embed/rust/core/src/plugin_desc.rs`, `embed/plugin/plugin_host.cc`, `embed/plugin/plugin_host.h`, `embed/BUILD.gn`
前置依赖: 1801, 1802

## 一、闭环目标

`embed/plugin/plugin_host.cc`（464 行）不是零 V8 依赖：`plugin_host.h` 直接包含 `v8/include/v8-fast-api-calls.h`，`PluginFunction` 持有 `v8::CFunction c_fn`；`Plugin` 持有 `base::NativeLibrary`、`std::vector` 与三张 `std::map`；`PluginHost` 还有 `plugin_li_`、`plugin_at_`、`obj_at_`、`loaded_path_li_`、`loading_plugin_`。动态库加载走 `base::LoadNativeLibrary`/`base::FilePath`/`base::PathService`。

可迁到 Rust 的只有 `ReadFunction` 中不碰 V8 的那段：ABI major、`struct_size` 与字段偏移、函数名、`argc`、参数 tag、返回 tag、可选参数名。`FastOf` 要把 `fast_entry` 指针解释成 `v8::CFunction` 并检查签名，必须留在 C++。

本卡只迁移这段描述符校验；注册表、动态加载、`Find`/`FindObj`/`FindMethods` 与 V8 绑定保持 C++。

## 二、核心设计与规范要求

1. **校验边界（`plugin_desc.rs`）**
   - Rust 接收 `web0_pl_fn_desc_t` 的地址与 `method` 标志，按 `struct_size` 逐字段判断在读取前是否越界，返回一个扁平的 `FnView`：`name`（指针 + 长度）、`ret_tag`、`entry`、参数 tag 的借用切片、可选参数名的借用切片、是否声明了 fast entry。
   - Rust 不读取 `fast_entry` 指向的代码，也不构造 `v8::CFunction`；`FastOf` 仍在 C++，用 Rust 已经校验过的 tag 列表做签名匹配。
   - `struct_size` 的探测必须与 `WEB0_PL_FIELD_END` 的偏移语义逐项一致；不要用 Rust 的 `#[repr(C)]` 大小取代 ABI 头里的字段偏移。

2. **注册表与热路径不动**
   - `PluginHost::Load`、`RegisterFn`、`RegisterObj`、`RegisterMethod`、`Find`、`FindObj`、`FindMethods` 保持 C++。`Find` 系列在每次插件调用上，迁 Rust 意味着每次调用跨 FFI，且描述符仍含 V8 `CFunction`，收益为负。
   - `Load` 期间 `plugin.register_fn(host)` 会回调 `RegisterFn`/`RegisterObj`/`RegisterMethod`，`loading_plugin_` 指向正在构建的 `Plugin`。注册表留在 C++ 才能保持这个重入与对象生命周期。

3. **兼容清理必须先等 1802**
   - 旧版 `FnDesc` 的 `struct_size` 探测是插件 ABI 的演进手段，不是本卡的防御式代码。1802 收口 ABI 之后再删，不能在本卡顺手去掉，否则旧插件会在读取字段前崩溃。
   - 重复加载、重复导出名、重复方法名的处理保持现有拒绝语义，不静默吞错。

## 三、测试

- Rust 单测：`struct_size` 恰好覆盖到 `entry`、缺 `arg_name_li`、缺 `fast_entry`、`argc` 为 0/上限/超上限、非法 tag、method 的 arg 0 不是 `RES`、合法函数与合法方法。
- C++ 侧运行 `web0_plugin_host_test` 与示例插件加载测试，确认 fast entry 签名不匹配仍被拒绝，注册表与 `Find` 行为不变。
- 运行 `web0_plugin_v8_test`，确认 `v8::CFunction` 的惰性构建路径未被改动。

## 四、相对参考路径

- `embed/plugin/plugin_host.cc`
- `embed/plugin/plugin_host.h`
- `embed/plugin/fast_call.cc`（`FastOf`）
- `crate/sdk/plugin_sys/src/lib.rs`（`FnDesc`/`ObjDesc` 字段）
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- `plugin_host.cc` 仍持有注册表与 `v8::CFunction`，不承诺压到 80 行；`ReadFunction` 的 V8 无关校验由 Rust 单一实现。
- `Find`/`FindObj`/`FindMethods` 不跨 FFI。
- `cargo test -p web0_core` 覆盖描述符单测；`./script/build.js web0_plugin_host_test web0_plugin_v8_test` 后运行对应测试。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。

### 甄别记录（2026-12-13）

- **核实**：`plugin_host.cc` 464 行；`plugin_host.h` 包含 `v8/include/v8-fast-api-calls.h`，`PluginFunction` 直接持有 `v8::CFunction c_fn`；`Plugin` 持有 `base::NativeLibrary`；`PluginHost` 有 `load_lock_`、`plugin_li_`、`plugin_at_`、`obj_at_`、`loaded_path_li_`、`loading_plugin_`，外加每个插件的 `fn_at`、`obj_at`、`method_li`。原卡“零 V8/Chromium UI 依赖”不成立。
- **核实**：`Load` 在插件 `main`/`register_fn` 执行期间通过 host 表回调 `RegisterFn`/`RegisterObj`/`RegisterMethod`，依赖 `loading_plugin_` 指向栈上正在构建的 `Plugin`；这是重入式注册，不能简单改成 Rust 全局表。
- **核实**：`ReadFunction` 的后半段 `FastOf` 会把 `fast_entry` 解释为 V8 fast callback 并生成 `v8::CFunction`，属于 V8 绑定；只有前半段 ABI/tag/name 校验可迁。运行时 `Find`/`FindObj`/`FindMethods` 在插件调用热路径，迁 Rust 反而增加 FFI。
- **分类 C（建议删除或缩为描述符校验）**：原卡“注册表整体迁 Rust、`plugin_host.cc` <80 行”不成立且收益为负。若保留，只做 `ReadFunction` 的前半段，并明确 `FastOf`、注册表、动态加载不动；这类清理的收益也有限，优先级应低于 1802 的 ABI 收口。
- **修订**：删除“零 V8/UI 依赖”“6 张 map/set 全迁”“<80 行薄封装”；行号引用改为符号名；去掉“不保留旧版 FnDesc 可选尾字段探测”的立即要求，改为等 1802。
- **依赖**：1801（core crate）与 1802（ABI 收口）都未归档；1902 本卡已建议删除，故从依赖中移除。
