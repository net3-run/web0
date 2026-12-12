# 2303 插件 SDK 消除 Buffer Live FFI 间接调用、Channel 双重分配与 Vec 批量跨界

目标包: `crate/sdk/plugin`, `crate/sdk/plugin_sys`, `embed/plugin`
目标文件: `crate/sdk/plugin/src/buffer.rs`, `crate/sdk/plugin/src/function.rs`, `crate/sdk/plugin/src/convert.rs`, `crate/sdk/plugin_sys/src/lib.rs`, `embed/include/web0_plugin.h`
前置依赖: 1802, 1803

## 一、闭环目标

清掉 `crate/sdk/plugin` 残留的 FFI 间接调用、多余引用计数往返、异步通道双重堆分配与 `Vec<T>` 逐元素跨界：

1. `Live::is_alive` 每次 `PinnedBuf::deref`/`len`/`OwnedBuf::as_slice` 都经函数指针 `(self.alive)(self.raw)` 跨 FFI 查询一个原子布尔。
2. `OwnedBuf::to_slot` 的 `State::Bytes` 先 `env.live()`（原子 +1）再立刻丢弃（`release` −1），只为检查上下文存活；紧接的 `env.buf_new(bytes)` 本身会校验。
3. `ChannelCall::poll` 同时堆分配 `Arc<ChannelState<R>>` 与 `Box<CallBlock<A, R>>`。
4. `Vec<T>` 转换每个元素一次 `env.at`/`env.put`，1,000 元素 = 1,001 次 FFI。

## 二、核心设计与规范要求

1. **`Live` 原子直读与零多余 `live()`**
   - `web0_pl_buf_live_t` 在 C ABI 暴露 `const _Atomic(uint32_t)* flag`（或 `web0_pl_buf_live_flag(live)` 返回 `const uint32_t*`），`Live` 保存该指针；`Live::is_alive()` 为单条 `AtomicU32::load(Acquire) != 0` 内联，零 FFI。`Drop` 仍调 `buf_live_release` 释放引用。
   - 删除 `OwnedBuf::to_slot` `State::Bytes` 分支的 `let _live = unsafe { env.live() }?;`，上下文失效由 `env.buf_new(bytes)` 的错误返回。
2. **`ChannelCall` 单次分配**
   - 把 `args: A` 并入 `ChannelState<A, R>`，`Arc::into_raw` 直接作为 `ChannelDesc.data`，`call_drop`/`poll` 用 `Arc::from_raw` 回收；删除 `CallBlock<A, R>` 与 `Box::into_raw`，`call_async` 从 2 次堆分配降为 1 次。
   - `std::sync::Mutex` 换 `parking_lot::Mutex` 由 1803 统一做，本卡不重复；`callback_check`/`abi_version`/`struct_size` 由 1802 删除，本卡不重复。
3. **`Vec<T>` 批量跨界**
   - `web0_pl_host_t` 增加 `arr_get_batch(env, arr, at, sys::Slot* out, uint32_t len)` 与 `arr_set_batch(env, arr, at, const sys::Slot* in, uint32_t len)`；`Vec<T>::from_slot`/`to_slot` 按 64 元素一批，栈上 `[sys::Slot; 64]`，尾部不足一批单独提交。
   - `Rest<T>` 复用同一批量路径，不再单独逐元素。

## 三、测试

- `crate/sdk/plugin/tests/value.rs`：`OwnedBuf`/`PinnedBuf` 上下文存活与关闭后空切片；`JsChannel::call_async`/`emit` 并发与取消；`Vec<T>` 0、1、63、64、65、1024 元素读写。
- 计数断言：一次 `PinnedBuf::deref` 的 `buf_live_alive` 调用为 0。

## 四、相对参考路径

- `crate/sdk/plugin/src/buffer.rs`
- `crate/sdk/plugin/src/function.rs`
- `crate/sdk/plugin/src/convert.rs`
- `crate/sdk/plugin_sys/src/lib.rs`
- `embed/include/web0_plugin.h`
- `embed/plugin/buffer.cc`

## 五、验收标准与执行命令

- `Live::is_alive()` 是内联原子加载，不再调函数指针；`OwnedBuf::to_slot` 的 `State::Bytes` 无 `env.live()`。
- `ChannelCall` 只分配 `Arc<ChannelState<A, R>>`；`Vec<T>` 按 64 槽位批量跨界。
- 执行 `cargo test -p web0_plugin`、`./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`cargo test -p web0_plugin` 可验；依赖 1802/1803 的 ABI 与锁收敛）。

- 前提核对：`buffer.rs` 的 `Live { raw, alive, release }` 仍 `(self.alive)(self.raw) != 0`；`OwnedBuf::to_slot` 的 `State::Bytes` 仍有 `let _live = unsafe { env.live() }?;`。`function.rs` 仍 `Arc::new(ChannelState::new())` + `Box::into_raw(Box::new(CallBlock { ... }))`，`ChannelDesc` 仍有 `abi_version`/`struct_size`，`invoke`/`emit`/`channel` 仍 `sys::callback_check`。`convert.rs` 的 `Vec<T>` 仍逐元素 `Value::get`/`set`。
- 已修：删掉“删除 `callback_check`/`abi_version`/`struct_size`”与“锁换 `parking_lot`”两条——1802 已收口 ABI 兼容检查，1803 已统一 `std::sync::Mutex`；本卡只保留 Live 直读、`OwnedBuf` 多余 `live()`、`ChannelCall` 合并分配、`Vec` 批量四条。行号改为 `Live::is_alive`/`OwnedBuf::to_slot`/`ChannelCall::poll`/`Vec<T>::from_slot` 符号。
- 排序：1802（ABI）→ 1803（锁/异步装箱）→ 本卡；若本卡先做，`ChannelState` 的字段会被 1803 再动一次。
- 与 P24 重叠：2402 改 `env.rs`/`handle.rs` 的借用与 `Own<T>`，与 `buffer.rs` 的 `Live` 无同文件冲突；两卡都改 `crate/sdk/plugin`，先 2303 再 2402 可让 2402 复用新的 `Live`。
- 结论：保留并收窄，A 类。
