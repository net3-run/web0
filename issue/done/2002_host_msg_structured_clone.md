# 2002 msg:host 去 Base64 + 脚本投递，补 ArrayBuffer BackingStore 转移

目标包: `embed/plugin`, `embed/client`
目标文件: `embed/plugin/host_channel.h`, `embed/plugin/host_channel.cc`, `embed/client/window.cc`, `embed/client/host_service_ui.cc`, `embed/plugin/plugin_context.cc`, `embed/plugin/host_service.cc`
前置依赖: 1705, 1303

## 一、闭环目标

1705 已把 `msg:host` 的载荷换成 V8 Structured Clone 字节：`SerializeMsgValue` / `DeserializeMsgValue` 负责值的序列化，page→host 已由 `HostService::PostHostMessage` 直接投递字节。剩下两处浪费：host→page 仍由 `Window::SendHostMessage` 调 `ScriptOfHostMessage` 拼出 `__web0Msg("<channel>","<base64>")` 再 `RenderFrameHost::ExecuteJavaScript`，多一次 Base64 膨胀与脚本编译；两个方向都还不能转移 `ArrayBuffer`。本卡清掉最后一跳 Base64/脚本，并补 `v8::BackingStore` 零拷贝转移。

## 二、核心设计与规范要求

1. **host→page 直接投递字节，删除 Base64 + 脚本**
   - `Window::SendHostMessage` 不再调用 `ScriptOfHostMessage` 与 `ExecuteJavaScript`：把 `(channel, bytes)` 投递到页面所在渲染线程，进入页面 isolate 后调用 `PluginContext` 安装的接收函数，值由 `DeserializeMsgValue` 就地还原。`__web0Msg` 这个全局名可以保留为接收函数本身，但不再由客户端拼接脚本来调用。
   - 删除 `host_channel.h`/`host_channel.cc` 中的 `ScriptOfHostMessage`、`DecodeHostMessage`、`kCallHead`/`kCallMid`/`kCallTail` 与 `base/base64.h` 依赖；`CheckHostMessage` 与 `kHostMessageByteMax`/`kHostMessageInFlightMax` 留在同一处。`host_channel.cc` 保持 C++ 单一实现，不预置 Rust 实现。
2. **零拷贝 `ArrayBuffer` 转移**
   - `send(win, channel, data, transfer_li?)` 与 `postHost(channel, data, transfer_li?)` 增加可选转移列表：对列表中的 `v8::ArrayBuffer`，`GetBackingStore()` 后 `Detach()`，把 `std::shared_ptr<v8::BackingStore>` 随消息跨线程移交给目标 isolate，接收侧用 `v8::ArrayBuffer::New(isolate, store)` 重建。
   - 转移列表里的对象必须是 `ArrayBuffer`；其余类型在调用点抛 `TypeError`，不做静默忽略。
3. **背压与字节预算不变**
   - 序列化后的缓冲字节数与转移的 `BackingStore` 大小都计入 `HostService` 的在途消息预算；超过 `kHostMessageByteMax` 或 `kHostMessageInFlightMax` 直接拒绝，不保留 Base64 兼容路径。

## 三、测试

- `embed/plugin/plugin_host_test.cc` 覆盖 `Map`/`Set`/`Uint8Array`/嵌套对象、`ArrayBuffer` 转移（发送方 `byteLength == 0`，接收方数据一致）、非 `ArrayBuffer` 转移列表报错，以及超预算拒绝。
- 对比 1MB/10MB 二进制消息在主脚本与页面间往返的耗时与峰值内存；确认无 `__web0Msg("...","...")` 脚本生成。

## 四、相对参考路径

- `embed/plugin/host_channel.h`
- `embed/plugin/host_channel.cc`
- `embed/client/window.cc`
- `embed/client/host_service_ui.cc`
- `embed/plugin/plugin_context.cc`
- `embed/plugin/host_service.cc`

## 五、验收标准与执行命令

- 全仓无 `ScriptOfHostMessage`、`DecodeHostMessage`、`base::Base64Encode`/`Base64Decode` 参与 `msg:host` 投递，`Window::SendHostMessage` 不再调 `ExecuteJavaScript`。
- `send` 与 `postHost` 的转移列表生效，接收方拿到同一 `BackingStore`；非 `ArrayBuffer` 元素抛 `TypeError`。
- 执行 `./test.sh` 与 `embed/plugin/plugin_host_test.cc`，两者 0 失败。

### 甄别记录（2026-12-13）

分类 B（剩余目标成立，但前提、目标文件与排序都变了，需按本记录改写后再认领）。

- 前提核对：1705 已把值改成 V8 Structured Clone，`plugin_context.cc` 的 `SerializeMsgValue`/`DeserializeMsgValue` 在用；page→host 的 `postHost` 已在 `HostService::PostHostMessage` 直接投递 `std::vector<uint8_t>`，不再 Base64。**原卡“JSON + Base64”只对 host→page 成立**：`Window::SendHostMessage`（`embed/client/window.cc`）仍调 `ScriptOfHostMessage` 拼 `__web0Msg("<channel>","<base64>")` 后 `ExecuteJavaScript`。
- 已修：删掉“废弃 JSON 字符串化”的旧结论；目标文件从 `embed/client/host/runtime.cc` 改为 `embed/client/window.cc`、`embed/client/host_service_ui.cc`、`embed/plugin/host_service.cc`；验收从“零 `__web0Msg`”改为“零 `ScriptOfHostMessage`/Base64/`ExecuteJavaScript` 投递”，因为接收函数本身仍可叫 `__web0Msg`。
- 排序：本卡不再等 `host_channel.cc` 的 Rust 迁移；原 P19 的 1901-1904 方案已撤销，`host_channel.cc` 与 `host_service.cc` 保持 C++ 单一实现。
- 与 P18/P19 重叠：原 P19 的 `host_channel`/`host_service` 迁移均已撤销，本卡只改投递层；`Window::SendHostMessage` 与 `HostService::PostHostMessage` 是主要落点。
- 结论：保留但改写，B 类。
- **本机阻塞点（2026-12-13 第二轮甄别裁定）**：无。上轮该行「Rust 侧消息通道未就位」为 P19 撤销前的残留表述，与卡内「`host_channel.cc` 保持 C++ 单一实现」「本卡不再等 Rust 迁移」自相矛盾，作废。C++ 全链路核实：host→page 唯一脚本注入点在 `Window::SendHostMessage`（`embed/client/window.cc:188`，`ScriptOfHostMessage` + `ExecuteJavaScript`）；page→host 已是纯字节直投（`HostService::PostHostMessage`，`host_service.cc:742`）；`SerializeMsgValue`/`DeserializeMsgValue` 两侧都在 `embed/plugin/plugin_builtin_bridge.cc:88-119`，页面接收函数 `__web0Msg` 由 `PluginContext::Install` 挂全局（`plugin_context.cc:266-285`），单进程下投递是进程内 task runner 转移，不动 engine；`crate/sdk/*` 与 `embed/rust/core` 对 msg:host 零参与。剩余工作全部落在 C++ embed 层，前置 1705、1303 已归档，随时可认领。
- **审查补记（2026-12-13，审查回灌定案）**：直投方案为 UI 线程按 main frame token 在 `context_li_` 找页面 `ContextRecord`，post 到其注册的渲染线程 runner，`msg_deliver` 全 kind 装 `BuiltinMsgDeliver`；`PostHostMessage` 的 `kind==kHost` 过滤不变，页面间互投不存在。转移用 V8 原生 `TransferArrayBuffer`，时序定案为「序列化（只注册 id）→ 预算 CheckHostMessage（wire+store）→ 服务接受 → 才 `DetachLiOf`」：服务拒收（在途满、UI 未起、关停中）一律抛错且发送方字节分文不动，`postHost` 的拒收由静默丢弃改为抛 `StateError`（与「不静默」口径一致）。入口校验拒绝重复 buffer 与已 detach 的 buffer（`TypeError`，文案区分「已卸下」与「不可卸下」）。旧注入路径全删：`ScriptOfHostMessage`/`DecodeHostMessage`/`kCall*`/Base64/`ExecuteJavaScript`/`AllowInjectingJavaScript` 零残留。1MiB 转移往返实测 0–1ms（旧路径 4 个数量级字节膨胀 + 每次脚本编译）。v8_test 用例对账：HEAD 26 + 本卡新增 8 = 34。
