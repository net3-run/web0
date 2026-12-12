# 2302 window_options 驻留键零分配解析与 cap_li 单趟位掩码构造

目标包: `embed/plugin`
目标文件: `embed/plugin/window_options.cc`, `embed/plugin/window_options.h`, `embed/plugin/plugin_context.h`
前置依赖: 1805

## 一、闭环目标

消除 `ReadWindowOp` 在每次 `web0:window` `open()` / `new_window` 调用时的 V8 临时字符串与 C++ 堆容器：

1. `FieldOf` 对每个固定字段执行 `object->Get(context, StringOf(isolate, name))`，`StringOf` 走 `v8::String::NewFromUtf8(kNormal)`，一次 `ReadWindowOp` 为 `"url"`、`"width"`、`"height"`、`"min_width"`、`"min_height"`、`"max_width"`、`"max_height"`、`"x"`、`"y"`、`"background"`、`"show"`、`"title"`、`"parent"`、`"trust"`、`"nav"`、`"mode"`、`"cap_li"` 新建 17+ 个字符串。
2. `CapLiOf` 先把 JS 数组每个能力名拷成 `std::string` 存入 `std::vector<std::string>`，再交给 `ParseCapLi`。

## 二、核心设计与规范要求

1. **固定属性名驻留**
   - `ReadWindowOp` 增加 `PluginContext* owner`（唯一调用点 `plugin_context.cc` 已有 `self`），由 `owner` 提供每 isolate 的驻留键：`PluginContext::key_li_` 在 1805 后是按 `id - 1` 的 `O(1)` 数组，`KeyOf(owner, id)` 直接返回 `v8::Local<v8::String>`。`FieldOf` 收 `v8::Local<v8::String>`，不再调 `StringOf(isolate, name)`。
   - 字段名与键 id 用一张编译期表（`kWindowFieldLi`，`std::array` 顺序即 id），`ReadWindowOp` 里不出现裸字符串。
2. **`CapLiOf` 单趟解析**
   - 遍历 `v8::Array` 时对每个元素用栈上 `v8::String::Utf8Value` 调 `CapOfName(std::string_view)`（`embed/plugin/cap.h` 的表来自 Rust `web0_cap`，已是唯一词表），命中后按位或进 `CapSet`；删除 `std::vector<std::string>`。
   - 未知能力名仍返回 `cap_li is an array of capability names` 的错误，不静默跳过。

## 三、测试

- `embed/plugin/plugin_host_test.cc` 覆盖 `ReadWindowOp` 全部选项字段、缺省值、非法类型、`cap_li` 合法/未知能力名。
- 加一个计数断言：一次 `ReadWindowOp` 的 `StringOf`/`NewFromUtf8` 调用为 0。

## 四、相对参考路径

- `embed/plugin/window_options.cc`
- `embed/plugin/window_options.h`
- `embed/plugin/cap.h`
- `embed/plugin/plugin_context.h`
- `embed/plugin/v8_test.cc`

## 五、验收标准与执行命令

- `window_options.cc` 不再对固定属性名调用 `StringOf(isolate, "...")`；`ReadWindowOp` 通过 `PluginContext` 的驻留键取字段。
- `CapLiOf` 不再构造 `std::vector<std::string>`，直接用 `CapOfName` 按位或。
- 执行 `./test.sh`、`./sh/clippy.sh` 与 GN 目标 `web0_plugin_host_test`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`web0_plugin_host_test` 可验；依赖 1805 的驻留键实现）。

- 前提核对：`embed/plugin/window_options.cc` 的 `FieldOf` 仍 `StringOf(isolate, name)`，`StringOf` 在 `v8_util.h` 用 `v8::String::NewFromUtf8(kNormal)`；`CapLiOf` 仍 `std::vector<std::string> text_li` 后 `ParseCapLi(text_li, cap, error)`。
- 已修：删掉“映射到 1902 Rust `cap` 静态表”的旧说法——`embed/plugin/cap.h` 的 `CapNameLi()` 已从 Rust `web0_cap`（`web0_cap_name`）取词表，`CapOfName` 可直接用；新增一个前提：`ReadWindowOp` 目前只收 `isolate`/`context`，要拿 `PluginContext::key_li_` 必须加 `PluginContext* owner` 参数（调用点 `plugin_context.cc` 已有 `self`）。目标文件补 `window_options.h` 与 `plugin_context.h`。
- 排序：1805（`KeyTable`/`KeyOf` 的 O(1) 数组索引）→ 本卡；若 1805 不先做，本卡要自带驻留表，和 1805 重复。
- 与 P19 重叠：1902 迁 `builtin.cc`/`grant_table`，不改 `window_options.cc` 与 `cap.h`。
- 结论：保留但改写，A 类。
