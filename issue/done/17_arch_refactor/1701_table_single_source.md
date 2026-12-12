# 1701 词表、状态码、事件与形状单表化

目标包: embed, web0_plugin
目标文件: ./embed/plugin/status.h, ./embed/plugin/window_shape.h, ./embed/plugin/event_kind.h, ./embed/plugin/cap.h, ./embed/client/cap.h, ./embed/client/cap.cc, ./embed/client/window_kind.h, ./embed/platform/native_window.h, ./embed/plugin/builtin.h, ./embed/plugin/builtin.cc, ./embed/plugin/v8_util.h, ./embed/plugin/plugin_context.cc, ./embed/client/host/runtime.cc, ./embed/client/window_create.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/client/host_service_ui.cc, ./embed/client/window_mgr.cc, ./crate/sdk/plugin/src/host.rs, ./embed/plugin/plugin_host_test.cc
前置依赖: 无

## 一、闭环目标

状态码、窗口形状、事件种类、能力名、窗口种类与原生窗口状态各只有一张表和一个映射入口。ABI 的 `web0_pl_*` 常量仍是数值权威，JavaScript 名、C++ 枚举、SDK 枚举都从各自的一张表得到；同一概念不再在 `runtime.cc`、`plugin_context.cc`、`builtin.cc`、`host_service.cc`、`window_create.cc`、`window_kind.h`、`native_window.h` 各写一遍 `switch`。新增一项或改一个名字只改一处，逐名/逐位对齐测试在编不过或跑不过时立刻指出漏改。

## 二、核心设计与规范要求

1. `embed/plugin/status.h` 是状态码到 JS 错误名与文本的唯一层。`StatusName(web0_pl_status_t)` 给出 `NotAllowed`/`NoWindow`/`Unsupported`/`StateError`/`Error`，`StatusText` 给出默认文本；`ThrowStatus(isolate, status, detail)`、`NamedError(isolate, context, name, text)`、`RefuseIfNoPending(...)` 是全部抛错入口。删除 `plugin_context.cc` 的 `BuiltinErrorName`/`BuiltinErrorText`、`runtime.cc` 的 `WindowErrorName`，以及 `v8_util.h` 的 `ThrowPlain`/`ThrowType`/`ThrowRange`/`ThrowStatus`；`v8_util.h` 只留 `StringOf`、`TextOf(char*, size_t)`、`TextOf(isolate, v8::Local<v8::Value>)`、`TextOf(info)`、`NumberField`、`SafeSubscriptionId`。所有直接 `v8::Exception::TypeError/Error/RangeError` 的调用点改为这张表的入口；`open` 参数里的 getter 已抛错时只走 `RefuseIfNoPending`，不覆盖原来的异常。
2. `embed/plugin/window_shape.h` 是形状位的唯一表。表项 `{name, bit}` 由 `ShapeKeyLi()` 暴露，`BuiltinShapeOf` 改为遍历它；`ShapeOf(bits, have, NativeWindowOptions)`、`ShapeBitsStatus(cap_bits, shape, have, runtime)`、`ExpandWindowMode(mode, ...)`、`SkipTaskbarStatus(cap_bits, skip)` 从 `plugin_context.cc`、`window_create.cc`、`host_service.cc` 移到这个头/实现。`window_create.cc` 里的 `IsPrivileged` 保留在客户端，`ShapeOf` 不再第二份。`platform/native_window.h` 提供 `PlatformCapBits(const WindowCapabilities&)`，由一张 `{成员指针, WEB0_PL_WINCAP_*}` 表生成；删除 `window_create.cc` 的 `CapBitsOf`、`plugin_context.cc` 的 `BuiltinPlatformCap` 里的 11 项手写数组。`decorated`/`frameless` 互斥的检查只留 `BuiltinShapeOf`/`ShapeOf` 一处。
3. `embed/plugin/event_kind.h` 是窗口事件与 app 事件的唯一表。窗口事件表项 `{name, kind, channel, merge}` 覆盖 `moved`…`unresponsive` 与 `closed`/`close`，`EventKindLi()`、`EventMaskOfName`、`EventNameOfKind`、`ChannelOfKind`、`KindBit` 都由它生成；删除 `plugin_context.cc` 的 `kEventKeyLi`、`host_service.cc` 的 `KindBit`/`ChannelOfKind` 手写 `switch`。`WindowEventKind`（`window_kind.h`）到 ABI 的映射也在表里，`Window::TellEvent` 只调 `AbiEventOf(kind)`。App 事件表项 `{name, AppEventKind}` 从 `lifecycle.cc` 的 `kAppEventNameLi` 移入，`AppEventName`/`AppEventOfName`/`AppEventBit`/`kAppEventAll` 共用一张表；`Runtime::DeliverAppEvent` 仍按 kind 组 payload，但不再维护名字表。
4. `embed/plugin/cap.h` 与 `embed/client/cap.h` 合成一个能力入口。`CapNameLi()` 是 `{name, bit}` 的只读表，位从 `web0_cap.h` 的 Rust 词表在首次调用时解析并缓存；`CapOfName`、`CapName`、`AllCap`、`AppPageCap`、`CapNameLi(set)`、`HasCap`、`IsSubsetOf` 都在这里。`WindowAction`、`WindowActionOf(WindowOpKind)`、`CapOf(WindowAction)`、`ActionName(WindowAction)` 也从 `window_mgr.cc` 的 `NameOf`/`CapOf` 两个 `switch` 移入。`builtin.h` 的 `kCapWinRead`…`kCapMsgHost` 字面量删除，`BuiltinExport.cap` 改成能力名 `const char*`（空串表示常量），第一次裁剪时解析成位并缓存；这样 Rust 词表是唯一权威，C++ 不再抄位。`host_service_ui.cc` 的 `kCapMsgHost` 检查改用 `CapOfName("msg:host")` 的缓存结果。
5. `WindowTrust`、`NavPolicy`、`WindowEventKind`、`NativeWindowState` 各有一对 `AbiOf*`/`*OfAbi` 表：`TrustOfAbi`、`NavOfAbi`、`AbiEventOf`、`WindowEventKindOf`、`StateOfAbi`、`AbiOfState`。`window_kind.h` 只留 `WindowTrust`/`NavPolicy` 与注释，`NativeWindowState` 留在 `native_window.h`；ABI 数值与字符串名不再散落在 `runtime.cc` 的 `ReadOpenOptions`（该函数在 1702 删除）和 `window_mgr.cc`。
6. `builtin.h` 的表项与绑定对齐：`web0:app` 的 `load` 只有移动端平台位、没有 `MakeBuiltinExport`/`BuiltinCall` 绑定，是 1001 未落地的半成品；本卡删掉这个表项与 `plugin_host_test.cc` 里断言它存在的用例，1001 落地时连同绑定一起加回。`BuiltinExport` 增加 `const char* cap` 后，`ConstantsMatchExports` 仍检查常量表与导出表一一对应；新增 `ExportsHaveBindings()` 测试（表项的名字在 `BuiltinCall`/`AppApi` 中可达，或它是常量）。`FindWindowConstant` 仍按名字查常量值，但与导出表的 `static_assert` 保留。
7. `v8_util.h` 不再叫“工具集合”：它只保留文本/数字读取，抛错与错误名全部归 `status.h`。`runtime.cc` 顶部的本地 `TextOf` 两个重载、`plugin_context.cc` 的 `Utf8` 都改为 `v8_util.h` 的同名函数；`ThrowNamed`、`ThrowStateError`、`Refuse` 全部改调 `status.h`。
8. 逐名/逐位对齐测试放在 `plugin_host_test.cc`（或新 `table_test.cc`，1709 抽夹具）：能力名逐个对 `web0_cap_of_name`/`web0_cap_name`；`BuiltinExport.cap` 逐个能解析；事件表对 `WEB0_PL_EVENT_*` 逐 kind 往返；形状表对 `WEB0_PL_SHAPE_*` 逐位往返；trust/nav/show 逐个 ABI 常量往返；平台能力位逐项与 `PlatformCapBits` 一致；app 事件名逐个往返。SDK 侧的 `WindowEventKind::of/abi` 在 1708 加同一组往返测试。

## 三、测试

- 单元：`table_test`（或 `plugin_host_test` 新增用例）覆盖上述逐名/逐位；未知能力名、未知事件名、未知形状位、`trust/nav/mode` 越界都返回拒绝而不是默认值。
- 行为：`web0:window` 的 `on` 接受名字数组与掩码，事件名与 ABI kind 一一对应；`web0:app` 的 `on` 名字表不变；`load` 在桌面与移动端表项都不存在（1001 前）。
- 构建：`bun script/build.js web0:web0 web0:web0_plugin_host_test`；`./test.sh`；`./sh/clippy.sh`。
- 对齐：`gn check //web0:web0_client` 与 `//web0:web0_plugin_host_test` 通过；新增表项没有让 `plugin_context` 重新 include 客户端头。

## 四、相对参考路径

- `./embed/include/web0_plugin.h`
- `./embed/plugin/builtin.cc`
- `./embed/plugin/plugin_context.cc`
- `./embed/client/lifecycle.cc`
- `./engine/src/ui/base/mojom/window_show_state.mojom`
- `./engine/src/third_party/blink/public/common/permissions/permission_utils.h`

## 五、验收标准与执行命令

- 状态码、形状、事件、能力、窗口种类、原生状态各有单一表；`runtime.cc`、`plugin_context.cc`、`builtin.cc`、`host_service.cc`、`window_create.cc`、`window_mgr.cc` 里不再有同概念的第二个 `switch`/数组。
- `web0:app.load` 的无绑定表项删除；`BuiltinExport.cap` 不再有 `kCap*` 字面量副本。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`、`cargo test -p web0_plugin -p web0_plugin_sys`。
- 未做（明确转卡）：`BuiltinExport.doc/args` 与 README 对齐归 1709；SDK 的 `of/abi` 表归 1708。

### 甄别记录

- 核验成立：`BuiltinErrorName`（`plugin_context.cc:134`）与 `WindowErrorName`（`runtime.cc:356`）是逐字相同的 `switch`；`v8_util.h` 目前只有 `TextOf/StringOf/ThrowPlain/ThrowType/ThrowRange/SafeSubscriptionId/NumberField/ThrowStatus`，没有错误名层；`kShapeKeyLi`、`ShapeOf`、`ShapeBitsStatus`、`ExpandWindowMode` 分散在 `plugin_context.cc`、`window_create.cc`、`host_service.cc`；`kEventKeyLi` 与 SDK `WindowEventKind::of/abi` 各一份；`CapBitsOf`、`BuiltinPlatformCap`、SDK `WindowCapabilities::of` 三份能力位映射；`web0:app.load` 只有表项与平台位，`Runtime::MakeBuiltinExport` 没有 `load` 分支。
- 改写：审计说“能力词表四份”把浏览器权限名（`PERM_LI`/`NameOf`）算进来了，那不是窗口能力；本卡只收 `web0_cap` 的七个窗口/消息/生命周期能力，权限词表不动。
- 改写：审计说 `CropBuiltin` “四处重复计算”，实际是四个调用点（`BindBuiltin`、`LoadBuiltin`、`EvaluateBuiltin`、`BuiltinSource`），不是每个模块算四次；缓存归 1703。
- 删改：`BuiltinExport.cap` 从位改为名字会多一次首次解析，但换来 Rust 词表唯一权威且只解析一次；热路径仍按位比较，不接受每次调用查名字。
