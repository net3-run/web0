# 0304 GC：不透明句柄、私有槽防环与外部内存记账

目标包: embed, web0_plugin
目标文件: ./embed/include/web0_plugin.h, ./embed/plugin/handle.h, ./embed/plugin/handle.cc, ./embed/plugin/plugin_env.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_host.h, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/example/plugin.c, ./embed/BUILD.gn, ./crate/sdk/plugin/src/handle.rs, ./crate/sdk/plugin/src/env.rs, ./crate/sdk/plugin/src/entry.rs, ./crate/sdk/plugin/src/lib.rs, ./crate/sdk/plugin_derive/src/resource.rs, ./crate/sdk/plugin_derive/src/sig.rs, ./crate/sdk/plugin_derive/src/export.rs, ./crate/sdk/plugin_derive/src/plugin.rs, ./crate/sdk/plugin/tests/value.rs, ./crate/sdk/plugin/tests/fn_li.rs, ./crate/sdk/plugin_sys/src/lib.rs, ./crate/sdk/plugin_sys/tests/layout.rs, ./crate/sdk/plugin_sys/tests/c/probe.c
前置依赖: 0303

## 一、闭环目标

Rust 有状态对象与 V8 GC 深度融合、写起来像普通 Rust 函数：插件用 `Own<T>` / `&T` / `&mut T` / `Take<T>` 配合纯函数即可把状态交给 JS 管理，既支持 GC 自动 `Drop` 也支持显式释放提前归还 OS 资源；通过 `v8::Private` 私有槽把 Rust 句柄持有的 JS 回调存回 V8 堆内，彻底消除跨语言循环引用；所有大资源向 V8 报告外部内存压力，不滞后回收；上下文销毁时全部状态在 JS 线程按顺序立刻释放，零残留。

## 二、核心设计与规范要求

1. 不透明 GC 句柄（主力资源模型，`Resource` trait）：
   - 插件结构体实现或标注 `#[web0_plugin::resource]`（可选覆写 `fn external_size(&self) -> usize` 报告堆外或 OS 资源估值）。
   - 函数返回 `Own<T>` 时，宿主从 `PluginContext` 的紧凑句柄槽表分配槽位（含代际号、`type_id`、借用计数 `borrow_state` 与指向 `Box<T>` 的指针），创建带 1 个内部字段的 JS 包装对象，通过 `v8::Object::SetAlignedPointerInInternalField(0, slot_ptr, tag)` 写入（`./engine/src/v8/include/v8-object.h:618`），同时用 `v8::Global::SetWeak` 绑定两阶段弱回调。
   - 纯函数入参直接写 `&T`（共享借用）、`&mut T`（独占借用，运行期防重入检查，重入立即抛错拒绝而非 UB）或 `Take<T>`（显式消费：立刻把槽置为已移出状态、扣减外部内存记账并把 `T` 所有权还给 Rust 释放，适合窗口/文件/DB 连接等需要确定性立即释放的资源）。已 `Take` 释放的句柄若再被 JS 传入，抛 `TypeError("resource closed")`。
   - 不依赖 `v8::External`（它没有终结器，`./engine/src/v8/include/v8-external.h:52`），也不用接入 Blink `cppgc`/Oilpan，完全独立于 Blink。
2. 外部内存记账：`Own<T>` 包装与 `Take<T>`/终结释放时，若 `external_size() > 0`，通过宿主持有的 `v8::ExternalMemoryAccounter`（`./engine/src/v8/include/v8-external-memory-accounter.h:38`）准确调用 `Increase`/`Decrease`，触发 V8 及时启动 Minor/Major GC。
3. 两阶段终结保证线程安全：`Global::SetWeak` 第一遍回调只调用 `Reset()`（不碰任何 V8 API），并调用 `SetSecondPassCallback`（`./engine/src/v8/include/v8-weak-callback-info.h:53`）；第二遍回调在 JS isolate 线程上安全执行 `Drop` 并释放槽位（禁止在第二遍回调里执行 JS）。
4. 打破 JS↔Rust 循环引用（`v8::Private` 私有槽）：
   - 宿主提供 `env.attach(target_obj, private_key, js_val)` 与 `env.attached(target_obj, private_key)`，底层使用 `v8::Private::ForApi`（`./engine/src/v8/include/v8-object.h:49`）在 JS 包装对象上挂不可枚举、JS 代码无法枚举访问的隐藏槽。
   - 当不透明句柄需要绑定 JS 回调时（比如窗口句柄上的 `move`、`close` 事件，1303 的 `on(win, kind, cb)`），Rust 侧不持有 `JsFunction` 强句柄，而是把回调存到该句柄对应的 JS 对象私有槽里，Rust 只通过轻量 ID 触发读取并调用。这样「JS 句柄 -> 回调闭包 -> 捕获 JS 句柄」整条引用环完全留在 V8 堆内，V8 标记清除 GC 原生自动回收整个环，无需 Rust 实现 `Trace` 宏。
5. 跨调用 JS 值句柄：
   - 强句柄 `Js<T>`：`env.keep(&value)` 在 `PluginContext` 的 O(1) freelist 槽表建 `v8::Global<v8::Value>`，返回带代际校验的整数句柄；`Js<T>` 标记 `!Send`（编译期拦住跨线程误用），Rust 侧 `Drop` 时若上下文未销毁即归还槽位。
   - 弱句柄 `WeakJs<T>`：`env.weak_ref(&value)` 建弱全局句柄，用于观察对象是否仍存活而不阻止 GC。
6. 临时 Rust 闭包变成 JS 函数：`env.create_function(closure)` 把闭包放进 `PluginContext` 闭包槽，返回弱句柄跟踪的 JS 函数，GC 回收或上下文销毁时 drop 闭包。
7. 上下文销毁顺序（不经过 GC，导航后立即清理）：
   1. 标记上下文已关闭，drop 全部挂起的 future（0306）；
   2. drop 全部闭包槽；
   3. 遍历仍存活的不透明资源槽，执行 Rust `Drop` 并将 `ExternalMemoryAccounter` 归零；
   4. `Reset` 并清空全部强/弱 `Js<T>` 全局句柄表，清除 `PluginContext`。
   5. worker 的 `PluginContext::OnWeak` 走同一条清理：先标记已关闭、调 `context_destroyed`（只做不碰 V8 的释放），再删上下文；不在 GC 弱回调里跑会触碰已回收 isolate 的插件代码。0302 目前在 `OnWeak` 里直接 delete、跳过 `Release`；0303 的每上下文键缓存让这个缺口可观察，本卡一并修。

### 实现

ABI 为 `0x00010002`，只追加：

- 状态码：`WEB0_PL_ERR_CLOSED = 4`（值已关闭：被 `own_take` 收回，或句柄已被丢弃）、`WEB0_PL_ERR_BORROW = 5`（本次调用正借用着这个资源）。
- 新标签 `WEB0_PL_TAG_RES = 12`：一个资源的包装对象，槽里是它的值字。计划里让 `&T`/`Take<T>` 走 `TAG_PTR`，实现时发现 `TAG_PTR` 同时表示「外部指针」和「包装对象」会让插件侧无法区分两者：`Slot` 里只有一个机器字，外部指针与槽地址长得一样。加一个标签之后，`SlotFromValue` 在边界上就能拒绝不是包装对象的对象，`TAG_PTR` 保持 0303 的含义不变。
- 新类型：`web0_pl_handle_t`（`uint64_t`，0 不是句柄）、`web0_pl_closure_call_t`、`web0_pl_closure_desc_t { abi_version, struct_size, data, call, drop }`（`drop` 复用 `web0_pl_drop_t`）。
- 宿主表追加 12 个入口，顺序固定：`own_new`、`own_take`、`borrow`、`attach`、`attached`、`keep`、`kept`、`drop_keep`、`weak_ref`、`weak_get`、`drop_weak`、`create_fn`。`host_check` 要求到 `create_fn` 为止的入口齐全；`plugin_sys`、`tests/layout.rs`、`tests/c/probe.c` 与之逐字段对应。

宿主：

- `embed/plugin/handle.h/.cc`：`PluginHandle` 持有三张表。资源与闭包用堆上单个 `HandleSlot`（地址稳定，包装对象的内部字段指向它）；强/弱句柄用 `std::deque<GlobalSlot>`（地址稳定，弱全局句柄持有它的地址），空槽用 freelist 复用。
- 包装对象：每上下文缓存一个 `v8::ObjectTemplate`，`SetInternalFieldCount(1)`，`NewInstance(context)`，`SetAlignedPointerInInternalField(0, slot, kSlotTag = 3)`。读回时先看 `InternalFieldCount() >= 1`（普通对象没有内部字段，直接读会 abort），再按 tag 读；tag 不符返回空指针而不是崩溃。`SetAlignedPointerInInternalField` 走 isolate 的 cpp heap，缺 cpp heap 的 isolate 直接拒绝并记日志，不空指针解引用。
- 槽的生命周期：包装对象的 `Global` 一旦置弱，槽就归两遍回调所有。第二遍 `Drop` 值、`Decrease` 记账、把槽从表里摘掉并 `delete`。上下文先一步销毁时 `Close` 只 drop 值，把 `owner` 置空并标记 `closed`，内存留给仍可能到来的第二遍回调——包装对象可能被同一 isolate 的另一个上下文（单进程下同源 frame 共用 isolate）持有，`Close` 不能假定它随上下文一起消失；`SlotOf` 对 `owner` 不符或 `closed` 的槽返回空，跨上下文的旧包装对象只得到 `ERR_CLOSED`。
- 句柄：`(generation:44 | slot+1:20)`。代际的起点是进程随机数，旧上下文或旧调用的句柄匹配的概率是 2^-44；槽复用时递增。弱句柄用 `Global::SetWeak()`（无回调的 phantom 弱句柄），V8 回收值后 `IsEmpty()` 为真，`weak_get` 读成 `TAG_NONE`。
- 借用：`borrow` 把 `{slot, exclusive}` 压进本上下文的借用栈；`RetainFrame`（0303 的调用帧）记下进入时的栈深，入口返回时——抛异常的调用也一样——倒序归还全部借用。所以借用不会活过一次调用，也不需要插件侧显式归还。`own_take` 遇到被借用的槽是 `ERR_BORROW`。
- 外部内存：`PluginHandle` 持有一个 `v8::ExternalMemoryAccounter`。`own_new` 时 `Increase`，`own_take`/第二遍回调/`Close` 时 `Decrease` 一次（`accounted` 标志防重复）。插件报的字节数先限幅，超过 `WEB0_PL_MAX_EXTERNAL_BYTES` 直接拒绝，避免 `Increase` 的 `int64_t` 转换与 V8 的上限检查。worker 的第二遍弱回调里 isolate 仍然活着（只是不能跑 JS），所以同样 `Decrease(isolate, size)` 真正记账。
- 私有槽：`Private::ForApi(isolate, text)`，按 key id 缓存在上下文里；`attach`/`attached` 用 `SetPrivate`/`HasPrivate`/`GetPrivate`，JS 枚举不到也读不到。
- `Close(v8::Isolate*)` 与 `Release()`：`Release()` 负责上下文本身（HandleScope + Context::Scope，清 embedder data，Reset 上下文全局），`Close` 负责插件侧状态，顺序是 `context_destroyed` → 闭包 → 资源 → 强/弱句柄 → 私有键 → 模块与键表，最后 `PluginHost::ContextDestroyed()`。`Close` 幂等，`~PluginContext` 复用同一条路径。
- worker 缺口（0302/0303 遗留）：`OnWeak` 第一遍只 `Reset` 锚点并登记第二遍；第二遍 `Close(info.GetIsolate())` 后 `delete`，第二遍里 isolate 仍活着、只是不能跑 JS。`Close` 在 isolate 非空时清 embedder data，`Prepare` 也给「只有 `context_destroyed`、没有 `context_created`」的插件记账。
- 资源类型：`PluginHost` 加一张进程级的 `type_id → (plugin, desc)` 表，`FindObj` 供 `own_new` 查 `drop` 与类型名；同一个 `type_id` 登记两次（同插件或跨插件）都返回 `WEB0_PL_ERR_ARG`。

SDK（Rust）：

- `handle.rs`：`Resource { DESC, TYPE_NAME, external_size() }`、`Own<T>`、`Take<T>`、`Ref<'scope, T>`、`RefMut<'scope, T>`、`Js<T>`、`WeakJs<T>`、`JsFn`。`Own::new(value)` 只装箱，返回时 `to_slot` 请宿主建包装对象；`Env::own(value)` 当场建立，并把包装对象记成上下文的句柄（不是一次调用的值字），`Own::value(env)` 凭句柄取回。`JsFn` 同样存上下文句柄，所以缓存在插件槽里的 `Own`/`JsFn` 跨调用仍有效，不会指向已经结束的 HandleScope。句柄类型都因为 `PhantomData<*mut T>` 而 `!Send`。
- `env.rs`：`ArgLi` 从 `entry.rs` 移到这里并成为公开接口（闭包也要它）；新增 `borrow`/`borrow_mut`、`own`、`keep`、`weak_ref`、`attach`、`attached`、`create_function`、`kept`。`create_function` 把 `Box<F>` 擦成 `void*`，`call`/`drop` 是单态化的 `extern "C"` 函数，没有 `dyn`；闭包的调用复用 `entry::run`（arena 帧、panic 捕获、异常抛出都一样）。
- 线程局部：`entry::run` 在 `CALL_ENV` 里记下本次调用的 env，`Js`/`WeakJs` 的 `Drop` 用它归还槽位。调用之外（上下文已销毁）丢下的句柄就不归还——上下文本来就带走了整张表。
- 引用参数不提供 `FromJs for &T`（与 `&str` 的实现冲突）。`#[export]` 把 `&T`/`&mut T` 改写成内部守卫：`let __web0_borrow_p = arg.borrow::<Point>(0, "p")?; let p: &Point = &*__web0_borrow_p;`，守卫里是裸指针加作用域标记，借用由宿主的调用帧归还（含 panic 路径）。描述符的标签写 `TAG_RES`。
- `Env` 参数：导出的函数第一位可以写 `env: &Env`（或 `Env`），宏把它传进去，不算参数、不进描述符。没有它，`Own` 只能在返回值上建立，`attach`/`create_function` 这类「调用内先做点什么」的写法就没法用。
- `#[resource]`：生成 `impl Resource`、`ObjDesc` 静态、类型 id 静态与 `extern "C" drop`；`#[resource(external_size = path)]` 指定字节数函数，`#[resource(type_name = "...")]` 改错误消息里的名字。`#[plugin]` 在内联写法里扫描 `#[resource]` 项，在 `fn_li` 写法里收 `obj_li = [path::Type]`，两者都登记到 `__WEB0_OBJ_LI`。
- 错误消息：`Take`/`&T` 拿到已收回的包装对象是 `TypeError("... the resource is closed")`，借用冲突是 `TypeError("... the resource is borrowed")`，类型不匹配是 `TypeError("... wants Point, got another resource")`，与 0303 的「函数名 + 参数名」前缀一致。

## 三、测试

计划里的用例：

- 不透明资源：`Own<T>` 创建 10 万个带 1 KB 外部内存声明的对象且不留引用，验证 V8 及时触发 GC 且 `Drop` 计数与外部内存记账完全归零；测试 `&mut T` 重入报错；测试 `Take<T>` 立即释放后二次调用报 `TypeError`。
- 防循环引用测试：Rust 不透明句柄绑定引用自身 JS 变量的回调闭包（`h` 与 `cb` 互引），丢弃外层引用并强制 GC 后，验证 `h` 触发终结、`Drop` 执行且 `FinalizationRegistry` 收到通知。
- 强句柄：keep 之后强制 GC，值仍可用；drop 之后引用释放，弱句柄变空。
- 上下文销毁：导航 100 次后 `Drop` 计数等于创建数，全部槽表与 `ExternalMemoryAccounter` 归零。
- 终结线程断言：所有 `Drop` 回调的线程 ID 必须等于创建它的 isolate 线程 ID。

实际跑到的：

- `cargo test -p web0_plugin`：37 个 `tests/value.rs` 用例全绿，含 0303 的旧用例与新增用例：
  - `Own<T>` 建包装、`Take<T>` 立即释放（`Drop` 计数 +1）、二次 `Take` 报 `resource closed`；
  - 共享借用读值、同一调用里两次共享借用可行、`&T` 与 `&mut T` 冲突报 `resource is borrowed`、借用随调用归还、类型不符报名字；
  - 外部内存记账（`external_size` 报 1024 字节，终结与 `own_take` 各归还一次，余额归零）；
  - 私有槽 `attach`/`attached`（挂上的 `on` 读得到，没挂的 `off` 读不到）；
  - `keep`/`kept`/`drop` 的槽表归零、弱句柄在值被回收后读到空、弱句柄与强句柄不混用；
  - `create_function`：宿主调用闭包得到 42，闭包随函数销毁跑一次 `Drop`；
  - 假宿主的代际校验：旧代际句柄 `ERR_CLOSED`；
  - 描述符：`&Meter` 参数是 `TAG_RES`，`env` 参数不占 `argc`、不进参数名表；
  - `tests/fn_li.rs` 用 `obj_li = [math::Counter]` 登记资源类型。
  `tests/value.rs` 的假宿主实现了完整的 12 个入口（槽表、借用栈、代际、私有槽、闭包），状态锁对失败的用例不中毒，失败的用例不会连累同进程的其它用例。
- `cargo test -p web0_plugin_sys -p web0_plugin_derive -p web0_plugin` 全绿（37 + 3 + 2 + 5，另有 7 个 doctest）。
- `./test.sh` 全绿（139 个 Rust 测试、73 个 JS 测试）。
- `./sh/clippy.sh` 无警告。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过；`engine/out/…/web0_plugin_host_test` 全绿：函数表与资源类型都登记，`FindObj` 按 `type_id` 找到资源描述符，插件自己核对宿主拒绝了重复的 `type_id`。

## 四、相对参考路径

- `./engine/src/v8/include/v8-persistent-handle.h:149`
- `./engine/src/v8/include/v8-weak-callback-info.h:49`
- `./engine/src/v8/include/v8-external.h:52`
- `./engine/src/v8/include/v8-object.h:49`
- `./engine/src/v8/include/v8-object.h:618`
- `./engine/src/v8/include/v8-external-memory-accounter.h:38`
- `./engine/src/v8/include/v8-isolate.h:1358`
- `./engine/src/v8/src/handles/global-handles.cc:826`（第一遍必须 `Reset`，否则 V8 的 `CHECK` 失败）

## 五、验收标准与执行命令

- `cargo test -p web0_plugin`、`cargo test -p web0_plugin_sys`、`cargo test -p web0_plugin_derive` 全绿。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过，宿主测试目标全绿。
- `./test.sh` 与 `./sh/clippy.sh` 通过。

### 未做与后续

- 真实 isolate 下的 GC 用例（10 万对象 + 强制 GC + `FinalizationRegistry` + 线程断言）没有加：`plugin_host` 的测试目标不链接 v8 平台，要跑真实 GC 需要先建 `v8::Platform`、带 `cpp_heap` 的 `CreateParams` 与任务队列，改动面在构建图上。因此「包装对象终结时外部内存归零」「`&mut` 重入」「终结线程」只在伪造宿主上验过表与 SDK 两侧的约定，没有在真实 V8 上验过 `SetWeak` 的两遍回调。这一条归 0309 的插件工具链与 bench，单开一个带 V8 平台的测试目标。
- 私有槽按进程键 id 共享：两个插件用同一个键名会在同一个对象上读写同一个私有槽。它们都是进程内可信代码，先按此记下；要隔离可以在键 id 里加插件名。
- `Option<&T>`、`&[u8]` 参数没有实现（前者要 `Option<Ref<T>>` 的重写，后者要新的标签），现在写出来是编译错误。
- `Take<T>` 之后包装对象仍然存在（JS 手里可能还有它），`Close` 前它的槽不回收，这是设计如此；如果 1303 需要「收回后立刻让对象失效的读」再补一个状态查询。
- 导出的 `js_name` 已校验成 JS 标识符，但 `#[plugin]` 还没有在展开期查重名；重名要到插件登记时被宿主拒掉（整个插件失败）。
- `&String`、`&Vec<u8>`、`&Option<T>` 这类引用参数仍按资源借用处理，会得到 `T: Resource` 的编译错误或运行期类型错误，还不是一条专门的诊断。
- 环境错误消息仍是 `env.rs` 里的字面量，没有收进 `error.rs`；生成标识符只按大小写区分，`Foo` 与 `FOO` 同模块会撞名。
