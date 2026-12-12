# 2002 msg:host 升级为 V8 Structured Clone 与零拷贝 BackingStore 传输

目标包: `embed/plugin`, `embed/client/host`, `embed/rust/core`
目标文件: `embed/plugin/host_channel.h`, `embed/plugin/host_channel.cc`, `embed/plugin/plugin_context.cc`, `embed/client/host/runtime.cc`
前置依赖: 1705, 1806, 1903

## 一、闭环目标

当前主脚本与页面之间的 `msg:host` 通信通过 `host_channel.cc` 将载荷做 JSON + Base64 编码后拼成 `__web0Msg(channel, "base64...")` 字符串并执行 JS eval。在单进程多线程架构下，主脚本与页面处于同一地址空间，该方案带来 33% 带宽膨胀、多次内存拷贝与 JS 解析器开销，且无法原生传递二进制缓冲。本卡将其全面升级为 V8 原生 Structured Clone（`ValueSerializer` / `ValueDeserializer`）+ 零拷贝 `v8::BackingStore` 转移。

## 二、核心设计与规范要求

1. **废弃 Base64 + JS eval 通道，切换为 V8 Structured Clone**
   - 发送侧在源 isolate（主脚本或页面）中直接调用 `v8::ValueSerializer` 将任意 JS 值（`Object`、`Array`、`Map`、`Set`、`Date`、`TypedArray`、`ArrayBuffer` 等）序列化为紧凑二进制块，不再走 JSON 字符串化、Base64 编码与 `ExecuteJavaScript`。
   - 接收侧在目标 isolate 中通过 `v8::ValueDeserializer` 反序列化后直接调用已注册的 V8 回调函数，零脚本编译与全局 `__web0Msg` 注入。
2. **零拷贝 `ArrayBuffer` 转移（Transfer List）**
   - `send(channel, data, transfer?)` 支持可选 `transfer` 数组（类似 `postMessage(msg, [buf])`）：对转移列表中的 `v8::ArrayBuffer`，通过 `GetBackingStore()` + `Detach()` 直接把 `std::shared_ptr<v8::BackingStore>` 跨线程移交给目标 isolate，大块二进制数据（截图、音视频帧、文件块）传输实现真正零拷贝。
3. **保留背压与字节预算**
   - 序列化后的缓冲字节数与转移的 `BackingStore` 大小继续计入 1903 `host_service` 的在途消息预算，超出上限直接拒绝，不保留旧 Base64 兼容回退路径。

## 三、测试

- 单元测试与集成测试覆盖复杂 JS 对象（`Map`/`Set`/`Uint8Array`/嵌套对象）、大 `ArrayBuffer` 零拷贝转移（验证发送方 `byteLength === 0` 且接收方指针地址一致）、以及超预算拒绝路径。
- 对比 1MB/10MB 二进制消息在主脚本与页面间往返的耗时与峰值内存。

## 四、相对参考路径

- `embed/plugin/host_channel.h`
- `embed/plugin/host_channel.cc`
- `embed/plugin/plugin_context.cc`
- `embed/client/host/runtime.cc`
- `embed/plugin/buffer.cc`

## 五、验收标准与执行命令

- 代码库中零 `__web0Msg` 字符串拼接与 Base64 通道代码。
- `msg:host` 原生支持 Structured Clone 与 `ArrayBuffer` 零拷贝转移。
- 执行 `./test.sh` 与跨线程消息集成测试全绿。
