# 0308 回调、资源方法与跨线程通道

目标包: embed, web0_plugin, web0_plugin_derive
目标文件: ./embed/include/web0_plugin.h, ./embed/plugin/callback.h, ./embed/plugin/callback.cc, ./embed/plugin/plugin_env.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/handle.h, ./embed/plugin/handle.cc, ./embed/plugin/plugin_host.h, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/example/plugin.c, ./embed/BUILD.gn, ./crate/sdk/plugin/src/function.rs, ./crate/sdk/plugin/src/handle.rs, ./crate/sdk/plugin/src/env.rs, ./crate/sdk/plugin/src/lib.rs, ./crate/sdk/plugin/src/error.rs, ./crate/sdk/plugin/src/entry.rs, ./crate/sdk/plugin/tests/value.rs, ./crate/sdk/plugin_derive/src/lib.rs, ./crate/sdk/plugin_derive/src/export.rs, ./crate/sdk/plugin_derive/src/plugin.rs, ./crate/sdk/plugin_derive/src/sig.rs, ./crate/sdk/plugin_derive/src/meta.rs, ./crate/sdk/plugin_sys/src/lib.rs, ./crate/sdk/plugin_sys/tests/layout.rs, ./crate/sdk/plugin_sys/tests/c/probe.c
前置依赖: 0304, 0306

## 一、闭环目标

页面把 JS 函数传给插件，插件能在 JS 线程同步调用，也能从后台线程经通道安全投递；有状态资源继续以「不透明句柄 + 纯函数」为主，同时可用 `#[export] impl T` 给句柄挂原型方法。两种形态共用同一套内部字段、`type_id`、借用检查与两阶段终结。

## 二、核心设计与规范要求

1. ABI `0x00010007`，只追加：
   - 新标签 `WEB0_PL_TAG_FN = 14`：可调用的 JS 函数，槽里是一次调用的值字；`SlotFromValue` 校验 `IsFunction()`，不是函数抛 `TypeError`，`ValueFromSlot` 返回该字。
   - `value_call(env, fn, recv, arg_li, argc, ret_tag, ret, thrown_message)`：在 JS 线程同步调 `v8::Function::Call`。`fn`/`recv`/参数都是槽，`recv` 空槽是 `undefined`；参数按 `ValueFromSlot` 还原（`TAG_BUF` 拷贝），`TAG_RES`、`TAG_BUF_MUT`、`TAG_FUTURE` 返回 `ERR_ARG`；返回值按 `ret_tag` 由 `SlotFromValue` 封送（新增 `Place::Return()`），`undefined`/`null` 是空槽；异常用 `TryCatch` 留在 env 上并返回 `THROW`，`thrown_message` 给出借用文本（落在上下文本次调用的 `text_li_`，重入安全）。调用返回后重查 `is_closed()` 与 `isolate->IsCurrent()`，是关闭的上下文返回 `ERR_STATE`，不读旧状态。参数上限 32。
   - 通道：`channel_new(env, fn, &id)`、`channel_call(id, desc, waker)`、`channel_emit(id, desc)`、`channel_drop(id)`，`web0_pl_channel_desc_t { abi_version, struct_size, data, run, drop }`，`run(env, fn, data)`。前两个参数之外的三个可从任意线程调；成功即由宿主接管 `desc`，`run` 在上下文 runner 上跑，之后 `drop(data)` 恰好一次；关闭通道或上下文时，尚未运行的 `desc` 在上下文线程上各 drop 一次，运行中的不取消。关闭后 `ERR_CLOSED`，没有 runner 的上下文 `ERR_STATE`（`desc` 留在插件手里）。
   - 资源方法：`add_method(host, type_id, desc)`，`desc` 复用 `web0_pl_fn_desc_t`，arg 0 是 `TAG_RES`，`argc = 1 + 声明参数数`；类型必须是本插件已登记的资源，同类型方法名唯一。
   - 新组追加在 `call_cancel` 之后：`value_call`、`channel_new`、`channel_call`、`channel_emit`、`channel_drop`、`add_method`。`host_check` 仍只要求到 `spawn_blocking`；`web0_plugin_sys::callback_check` 按 `struct_size` 判这一组，SDK 读新表项前先过它，旧宿主得到 `ERR_ABI`。
   - `WEB0_PL_MAX_ARGS = 32` 是描述符与 `value_call` 共同的参数上限，宿主的两处检查与 `plugin_sys::MAX_ARGS`、`layout.rs`/`probe.c` 共用。`value_call` 先校验 `ret_tag`（`NONE..=FN`，除 `RES`/`BUF_MUT`/`FUTURE`），非法标签返回 `ERR_ARG`；参数放在栈上，不分配。
2. 宿主侧：
   - `callback.h/.cc` 是通道服务。进程注册表 `id -> ChannelEntry`（`base::Lock`），id 单调递增、永不复用。`ChannelTask` 用原子状态 `kQueued/kRunning/kDone/kCancelled` 保证描述符恰好 drop 一次；`ChannelEntry` 持 `v8::Global<v8::Function>`、`runner`、上下文 `alive` 标志、加锁的排队列表与 `ChannelRunCallback`。没有 runner 就退役到进程级「无序列」列表，由该上下文的 `Close` 在 isolate 线程上 reset global。
   - `ChannelTable` 每上下文一张（`PluginContext::channel()`），由上下文注入 run 回调；`PluginContext::RunChannel` 在 HandleScope/Context::Scope 里套 `RetainFrame`，再 `task.Run(&env_, fn)`，异常吞掉记日志，之后调用 ABI waker。`PluginContext::Close` 先 `channel_.Close(isolate)`（drop 未运行的 desc、reset 函数），再 `async_.Close()`，再句柄与字节。
   - 投递失败的所有权：`PostTask` 返回 false 时把任务从队列摘下（`Unqueue` 报告是否摘下）。摘下即描述符回到插件，`Abandon()` 把状态从 queued 改成 cancelled 并清空描述符而不 drop，返回 `ERR_STATE`；没摘下说明关闭已经取走并 drop 了它，返回 `OK`。`channel_drop` 把描述符先放进进程级退役表，只投一个取消任务，`Global` 只由该上下文的 `Close` 重置：`~ChannelEntry` 的 `DCHECK` 要求函数已空，`Global` 不会在 isolate 线程之外析构。
   - 资源方法用 `PluginHandle` 的每类型 `FunctionTemplate` 缓存：类型模板不挂回调、可被构造（`NewInstance` 需要），`InstanceTemplate()` 内部字段 1；方法挂 `PrototypeTemplate()`（`DontEnum`，方法描述符作为 `External` 数据，`ConstructorBehavior::kThrow`），实例化后把原型的 `constructor` 置 `undefined` 并检查 `Maybe<bool>`。方法名拒绝 `constructor`/`__proto__`/`prototype`。实例仍用 0304 的 `HandleSlot` 内部字段，`SlotOf`/`ResourceOf`/`Borrow`/弱回调与两阶段终结完全复用；方法回调 `PluginCallback::MethodCallback` 与函数共用 `RunEntry`，`info.This()` 作为 arg 0；空 `arg_tag_li` 的方法描述符被拒。
   - `PluginHost` 按 `type_id` 存方法描述符，`FindMethods(type_id)` 供 `PluginHandle` 读；`PluginFunction`/`Tag` 校验与函数登记共用 `ReadFunction`。表在上下文存活期间不变。
3. SDK：
   - `function.rs` 新增 `JsFunction<'scope>`（`TAG_FN`、`!Send`、`FromJs`/`ToJs`）、`CallArgs`（0–4 元组，`MAX_CALL_ARGS = 4`）、`Env::call(f, this, args)`、`Env::channel(&f)`、`JsChannel`。
   - `JsError::pending_text(text)`（`pub(crate)`）：页面抛出后异常留在上下文上，带上宿主给的文本；入口看到 pending 只返回 `THROW`。
   - `JsChannel` 是 `Send + Sync + 'static`，只持 id 与一个 `Arc`；最后一个引用 drop 时调 `channel_drop`。`call_async(args)` 返回 `'static` future：首次轮询建描述符并 `channel_call`（零 ABI waker），参数在函数线程的 `run` 里封送，std waker 由 0306 的轮询 waker 构造，`run` 完成后唤醒；`emit(args)` 只投递。参数与结果要求 `ToJs + Send + 'static`；`R` 用 `for<'a> FromJs<'a>`。通道关闭、无 runner 分别映射 `Closed`/`State`。
   - `env.keep(&f)`/`env.attach` 复用 `ToJs`；`Js<T>` 在 `ArgLi::borrow_at` 里强引用包装对象，嵌套调用期间资源不会被回收。
   - 通道调用的 run 在 JS 线程上套 `enter_call` 与 `arena::enter`（与 `entry::run` 一致），调用帧先于唤醒结束；结果状态用 `std::sync::Mutex`，与 `task.rs` 同理，SDK 只依赖 `web0_plugin_sys`。
   - `#[export] impl T`：`export` 属性接受 `ItemImpl`（`syn::Item` 分派），每个 `#[export]` 方法生成入口：arg 0 用 `borrow_mut::<T>`/`borrow` 拆接收者，其余参数按普通参数与偏移，`Result`/错误/返回值规则复用；`async fn` 方法、按值 `self`、带 `js_name` 的 impl、trait impl、泛型 impl、非 `Resource` 类型（`Resource` 约束编译期断言）与同类型内重名在展开期报错。
   - `#[plugin]` 扫描模块内 `Item::Impl`（必须带 `#[export]`），生成模块内的 `__web0_method_li()`（`type_id as usize` 与方法描述符），登记时在函数与资源之后调 `add_method`；方法名唯一性在此再查一次；元数据写 `method <plugin> <type> <name> <receiver> <args> <ret> <docs>` 一行。模块内的 `#[resource]` 结构体总是登记（与 `obj_li` 按标识符去重），混合写法不再丢掉类型；`resource.rs` 的标识符统一走 `sig::js_ident`，`r#` 标识符不再触发宏 panic。
4. 重入与借用：`value_call` 会跑任意 JS，可能重入插件。外层 `&mut T` 的借用在整个嵌套调用期间保持，回调里再借同一资源得到 `TypeError("... the resource is borrowed")`；这是安全边界，文档写明并由测试覆盖。SDK 的强句柄让包装对象在嵌套调用里活着。
5. `JsFn`（`create_function` 创建的插件函数）与 `JsFunction`（页面传入的函数）分开命名；两者都不 `Send`，跨线程只走 `JsChannel`。
6. 不暴露 `new T()`：原型可见但 `obj.constructor` 置 `undefined`，页面不能自己实例化；不做继承、`class`、`Symbol` 方法、迭代器与属性描述符。V8 的真实行为归 0309 真机用例。

## 三、测试

- 假宿主（`tests/value.rs`，96 项全绿）：`TAG_FN` 描述符与 `FromJs`；`value_call` 的 `this`、参数、普通返回与抛异常（文本经 `thrown_message` 回来）；返回 `undefined` 时留空槽并回 `OK`，由插件类型拒绝；`keep` + `kept` + 调用；`JsChannel` 的 `channel_new`/`call_async`/`emit`/`emit_from_thread`/`drop`、唤醒回到测试线程、关闭后 `Closed`、desc 恰好 drop 一次、上下文关闭取消在途调用、宿主拒绝投递时参数块恰好释放一次；资源方法描述符（arg0 `TAG_RES`、`argc`、返回）与 `add_method` 登记/重名/未知类型/`constructor` 名拒绝；方法与纯函数混用同一 `Own<T>`，`Take` 后双方 `resource closed`；`&mut self` 持有期间嵌套借同值报 `resource is borrowed`；短表宿主对 `value_call`/通道组返回 ABI。
- 编译失败用例（`src/lib.rs` doctest）：async 方法、按值 `self`、非 `Resource`、方法重名。
- 宿主测试（无 V8，`plugin_host_test.cc`，58 项全绿）：`ChannelTable` + `base::TestSimpleTaskRunner` 验投递、运行、关闭、取消、无 runner、alive 关闭与恰好一次 drop；拒绝投递的 runner 把描述符留给插件（`ERR_STATE`，零 drop），关闭在投递中取走调用时只 drop 一次并回 `OK`；`RetainFrame` 直接测试文本与字节借用的归还；`FindMethods` 读 C 插件登记的 `move`（arg0 `RES`）并调用其入口。
- 真实 V8（归 0309）：`Function::Call` 与 `this`/异常；`FunctionTemplate` 的 `NewInstance` 能构造实例（类型模板可构造、无回调）、原型带方法、`constructor` 为 `undefined`、`new T()` 不可达；10 万实例 GC；跨线程通道在 isolate 线程执行、关闭时在途调用；通道调用的字符串/缓冲槽在 `RetainFrame` 后不增长；`channel_drop` 后 `Global` 只在该上下文 `Close` 重置。
- `./test.sh`（196 项 nextest）、`./sh/clippy.sh`、`bun script/build.js web0:web0 web0:web0_plugin_host_test` 全绿。

## 四、相对参考路径

- `./engine/src/v8/include/v8-function.h:60`
- `./engine/src/v8/include/v8-template.h:586`
- `./engine/src/v8/include/v8-persistent-handle.h:149`
- `./engine/src/v8/include/v8-weak-callback-info.h:49`

## 五、验收标准与执行命令

- ABI `0x00010007` 追加完成；`host_check` 仍到 `spawn_blocking`，`callback_check` 按 `struct_size` 门控新组，旧宿主返回 `Abi`。
- `cargo test -p web0_plugin -p web0_plugin_derive -p web0_plugin_sys`、`./test.sh`、`./sh/clippy.sh` 通过。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过，宿主测试全绿。
- 未做：真实 V8 的回调/原型/通道用例归 0309；`JsChannel` 的跨线程结果 future 复用 0306 的 waker，不新增完成槽。

- 审查修复：通道投递失败时按「是否拿回任务」决定所有权（ERR_STATE 插件保留、OK 宿主已释放）、资源类型模板改可构造并保留方法模板 kThrow、`RunChannel` 加保留帧、SDK 通道调用补调用帧与 arena 帧、通道退役单源、`value_call` 返回值标签校验与关闭后复查、方法名保留（constructor/__proto__/prototype）、空标签与混合资源登记、原始标识符与 doctest 围栏；std Mutex 与少量热路径分配留档。真实 V8 的构造/原型/GC/通道用例归 0309。
