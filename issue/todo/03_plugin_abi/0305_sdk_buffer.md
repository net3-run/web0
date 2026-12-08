# 0305 二进制：零拷贝缓冲

目标包: embed, blink-plugin
目标文件: ./embed/plugin/buffer.h, ./embed/plugin/buffer.cc, ./crate/blink_plugin/src/buffer.rs
前置依赖: 0303, 0304

## 一、闭环目标

JS 的 `Uint8Array` 进 Rust 是借用、零拷贝；Rust 的 `Vec<u8>` 交给 JS 是所有权转移、零拷贝，GC 回收时才释放。

## 二、核心设计与规范要求

1. 借用类型 `Buffer<'scope>`（只读）与 `MutBuffer<'scope>`（可写）。参数标签是 `buf`，宿主取视图所在缓冲的数据指针与字节偏移，确认未 detach 后填进参数槽。寿命只有这一次调用。
2. 拥有类型 `Buf`（`Box<[u8]>`）。返回给 JS 时宿主建外部 backing store，再由它建 `ArrayBuffer`，deleter 里 drop Rust 的 Box。backing store 由 `shared_ptr` 管理，JS 对象 GC 之后才释放。
3. 外部内存记账用 `ExternalMemoryAccounter`，旧的 `AdjustAmountOfExternalAllocatedMemory` 已标废弃。不记账时大缓冲要等下一次 Major GC 才回收。
4. 异步函数的借用缓冲：future 会跨多次轮询，宿主持有 backing store 的引用把数据钉住，直到 future 结束（0306）。同步函数不钉，开销为零。
5. detach 冲突：借用期内 JS 不能运行（回调内禁止微任务），所以不会 detach；借用结束后指针即失效，由 `'scope` 在类型上保证。
6. 字符串：`&str` 参数要转成 UTF-8。两字节字符串必然有一次拷贝，放进宿主栈上的线程局部缓冲；`#[blink(one_byte)]` 变体只接受单字节字符串，直接借用，不拷贝。
7. 快速路径里的二进制见 0307：本版 V8 不再直接支持 TypedArray 参数，按普通值传入，回调里用同一个宿主函数解包。

## 三、测试

- 1 GB 的 `Uint8Array` 传入求和：耗时与长度成线性，插件侧零分配（用计数分配器断言）。
- Rust 返回 100 MB 缓冲：GC 后 deleter 被调恰好一次，drop 计数正确。页面 `transfer()` 之后原视图失效，Rust 侧不出错。
- 异步函数持有借用缓冲跨越一次唤醒，数据不变。
- 基准：入参与出参各一档，对照“拷贝一次”的实现，数字进 1202。

## 四、相对参考路径

- `./engine/src/v8/include/v8-array-buffer.h:110`
- `./engine/src/v8/include/v8-array-buffer.h:372`
- `./engine/src/v8/include/v8-array-buffer.h:405`
- `./engine/src/v8/include/v8-external-memory-accounter.h:38`
- `./engine/src/v8/include/v8-primitive.h:231`

## 五、验收标准与执行命令

- `cargo test -p blink-plugin` 与宿主测试目标里上述用例全绿。
