# 0305 二进制：同步与异步零拷贝缓冲

目标包: embed, web0-plugin
目标文件: ./embed/plugin/buffer.h, ./embed/plugin/buffer.cc, ./crate/web0_plugin/src/buffer.rs
前置依赖: 0303, 0304

## 一、闭环目标

JS 的 `Uint8Array` / `ArrayBuffer` 进 Rust 是零拷贝借用；Rust 的 `Vec<u8>` / `Box<[u8]>` 交给 JS 是所有权转移、零拷贝，由 V8 GC 回收释放。异步场景下钉住底层 `BackingStore` 保持零拷贝且不产生悬垂指针。

## 二、核心设计与规范要求

1. 同步借用类型 `Buf<'scope>`（暴露 `&[u8]`，只读）与 `MutBuf<'scope>`（暴露 `&mut [u8]`，可写）。参数标签是 `buf`，宿主取视图所在缓冲的数据指针与字节偏移，确认未 detach 后直接填进参数槽。寿命只有这一次同步调用。
2. 拥有类型 `OwnedBuf`（及直接支持返回 `Vec<u8>` / `Box<[u8]>`）：返回给 JS 时，宿主通过 `v8::ArrayBuffer::NewBackingStore` 建外部 backing store，再包装为 `Uint8Array` 或 `ArrayBuffer`，deleter 里 drop Rust 的切片所有权（谁分配谁释放）。
3. 外部内存记账用 `ExternalMemoryAccounter`（`./engine/src/v8/include/v8-external-memory-accounter.h:38`），旧的 `AdjustAmountOfExternalAllocatedMemory` 已标废弃。分配与 deleter 释放必须成对更新记账，否则大缓冲要等下一次 Major GC 才回收。
4. 异步函数的零拷贝借用 `PinnedBuf`：future 会跨多次轮询与后台线程，宿主入口取视图的 `std::shared_ptr<v8::BackingStore>`（`./engine/src/v8/include/v8-array-buffer.h:372`）并持有引用将其钉住，直到 future 完成或取消被 drop（0306），确保底层内存绝不 UAF。文档明确约定：异步期间 JS 侧不得向同一个正在被插件读取的 `Uint8Array` 写入；若页面需要自由改写缓冲，插件函数入参改为 `Vec<u8>`（入口一次性拷贝）。同步函数不用钉住，开销为零。
5. 同步 detach 冲突：同步借用期内 JS 不能运行（回调内禁止微任务），所以不会发生 `transfer()`/`detach`；借用结束后指针即失效，由 `'scope` 在 Rust 类型系统上编译期保证。
6. 字符串：`&str` 参数要转成 UTF-8。单字节内部表示优先直接读取或零额外堆分配进栈上短缓冲，两字节 UTF-16 字符串经宿主线程局部复用缓冲转码（避免反复 malloc），`#[web0(one_byte)]` 变体只接受单字节序列字符串并直接零拷贝借用指针。
7. 快速路径里的二进制见 0307：V8 161 Fast API 不再直接支持 TypedArray 参数，按普通 `Local<Value>` 传入，入口通过同一套内联解包函数提取指针，避免慢路径参数封送与创建开销。

## 三、测试

- 1 GB 的 `Uint8Array` 传入同步求和：耗时与长度成线性，插件侧零分配（用计数分配器断言）。
- Rust 返回 100 MB `Vec<u8>`：GC 后 deleter 被调恰好一次，drop 计数与 `ExternalMemoryAccounter` 归零。页面 `transfer()` 之后原视图失效，Rust 侧校验拦截不出错。
- 异步函数持有 `PinnedBuf` 跨越唤醒与 `spawn_blocking`，即使 JS 侧丢弃原引用并强制 GC，数据仍完整无损且在 future drop 后正常释放 `BackingStore`。
- 基准：入参与出参各一档，对照「拷贝一次」的实现，数字进 1202。

## 四、相对参考路径

- `./engine/src/v8/include/v8-array-buffer.h:110`
- `./engine/src/v8/include/v8-array-buffer.h:372`
- `./engine/src/v8/include/v8-array-buffer.h:405`
- `./engine/src/v8/include/v8-external-memory-accounter.h:38`
- `./engine/src/v8/include/v8-primitive.h:231`

## 五、验收标准与执行命令

- `cargo test -p web0-plugin` 与宿主测试目标里上述用例全绿。
