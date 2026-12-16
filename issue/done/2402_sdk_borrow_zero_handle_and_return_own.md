# 2402 插件 SDK 借用与 Own 返回零持久句柄分配、槽位世代去逐次 CSPRNG

目标包: `crate/sdk/plugin`, `embed/plugin`
目标文件: `crate/sdk/plugin/src/env.rs`, `crate/sdk/plugin/src/handle.rs`, `embed/plugin/slot_table.h`
前置依赖: 1802, 1805

## 一、闭环目标

消除 Rust 插件每次借用资源（`&T`/`&mut T`/资源方法 `&self`）与返回新资源（`Own<T>`）时的 3 次 FFI 与 `v8::Global` 持久句柄分配/释放，以及宿主槽位扩容的逐次 CSPRNG：

1. `ArgLi::borrow_at` 调 `host.borrow` 后无条件 `env.keep_slot`（FFI #2，分配持久 `v8::Global`），`Ref`/`RefMut` 析构时 `Js::drop` → TLS `CALL_ENV` + `host.drop_keep`（FFI #3）；`Ref<'scope, T>` 受 `'scope` 约束，逃不出当前调用。
2. `Own<T>::to_slot` 在 handle 为 0 时调 `env.own_new`（FFI #1）拿 `word`，又 `env.keep_word(word)`（FFI #2）申请持久句柄，返回值封装结束 `Own<T>` 析构时 `host.drop_keep`（FFI #3）释放。
3. `embed/plugin/slot_table.h` 的 `SlotTable::Add` 每新增一个槽位执行 `base::RandUint64() & kGenerationMask`。

## 二、核心设计与规范要求

1. **`Ref`/`RefMut` 持调用期 `Value<'scope>`**
   - `Ref<'scope, T>`/`RefMut<'scope, T>` 的 `wrapper: Js<T>` 换成 `wrapper: Value<'scope>`（`Value` 是 `Copy`，只存 `slot.u.val`）；`value()` 直接返回 `self.wrapper`，不再 `Result`/`keep_slot`。
   - `ArgLi::borrow_at` 删除 `self.env.keep_slot(slot, false)`，只返回 `(out, Value::from_word(slot.u.val))`；`Js<T>` 仍用于跨调用的 `Env::own`/`attach` 路径，不删类型。
2. **`Own<T>::to_slot` 直返调用期 word**
   - `self.handle.get() == 0` 时，`own_new` 成功后直接返回 `value_slot(word)`，不调 `env.keep_word`；`Own::drop` 的 `release_handle` 只在 handle != 0 时执行（已有）。`Env::own(value)` 显式需要中途多次访问 wrapper 时才创建持久句柄。
3. **槽位世代轻量 PRNG**
   - `SlotTable` 增加 `rng_state: u64`，构造时只调一次 `base::RandUint64()` 播种；`Add` 用内联 `SplitMix64` 生成新槽位初始 `generation`，删除逐槽 `base::RandUint64()`。
   - `handle.cc`/`buffer.cc` 不再各自持有 PRNG；`PluginHandle::ctor_li_` 与 `BufferTable::pin_count_li_` 的扁平化归 1805，本卡不重复。

## 三、测试

- `crate/sdk/plugin/tests/value.rs` 与 `embed/plugin/handle_test.cc`：`&T`、`&mut T`、`Ref::value`、`Own::new` 直接返回、`Env::own` 中途 `attach` 后返回、重入借用冲突、跨上下文伪造句柄拒绝。
- 计数断言：一次资源方法调用的 `keep_slot`/`drop_keep` 为 0；`SlotTable::Add` 的 `base::RandUint64` 为 0。

## 四、相对参考路径

- `crate/sdk/plugin/src/env.rs`
- `crate/sdk/plugin/src/handle.rs`
- `embed/plugin/slot_table.h`
- `embed/plugin/handle.h`
- `embed/plugin/buffer.h`

## 五、验收标准与执行命令

- `ArgLi::borrow_at` 与 `Own<T>::to_slot`（未预先 `Env::own` 路径）不调 `keep_slot`/`keep_word`/`drop_keep`。
- `SlotTable::Add` 不逐槽调 `base::RandUint64()`；`ctor_li_`/`pin_count_li_` 的容器形态由 1805 负责。
- 执行 `cargo test -p web0_plugin`、`./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`cargo test -p web0_plugin` 可验；`ctor_li_`/`pin_count_li_` 已由 1805 覆盖）。

- 前提核对：`env.rs` 的 `borrow_at` 仍 `self.env.keep_slot(slot, false).map(Js::from_handle)`；`handle.rs` 的 `Ref`/`RefMut` 仍 `wrapper: Js<T>`，`value()` 走 `Js::value` → `env.kept`；`Own<T>::to_slot` 仍 `let handle = env.keep_word(word)?`。`slot_table.h` 的 `SlotTable::Add` 仍 `fresh->generation = base::RandUint64() & kGenerationMask`。
- 已修：把“`handle.cc:237`/`buffer.cc:15` 逐次 `base::RandUint64()`”改为 `slot_table.h` 的 `SlotTable::Add`（1707 已把两张表收进 `SlotTable`）；删掉 `ctor_li_` 与 `pin_count_li_` 两条（1805 已明确覆盖 `handle.h:268` 与 `buffer.cc:213-248`）；目标文件从 `handle.cc`/`buffer.cc` 改为 `slot_table.h`。
- 排序：1802（ABI）→ 1805（`ctor_li_`/`pin_count_li_` 扁平化）→ 本卡；本卡先做也不会与 1805 同文件冲突，但 1805 会再动 `slot_table.h` 的相邻代码。
- 与 P24 其它卡重叠：2303 改 `buffer.rs` 的 `Live` 与 `ChannelCall`，本卡改 `env.rs`/`handle.rs`/`slot_table.h`，不同文件；2303 先做可让本卡的 `Value` 借用路径复用新的 `Live`。
- 结论：保留并收窄，A 类。
