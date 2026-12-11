# 0303 SDK：值、元组转换、驻留键与同步函数

目标包: web0_plugin, web0_plugin_derive, web0_plugin_sys, embed
目标文件: ./embed/include/web0_plugin.h, ./embed/plugin/plugin_env.h, ./embed/plugin/plugin_env.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_host.h, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/example/plugin.c, ./embed/BUILD.gn, ./crate/sdk/plugin_sys/src/lib.rs, ./crate/sdk/plugin_sys/tests/layout.rs, ./crate/sdk/plugin_sys/tests/c/plugin.c, ./crate/sdk/plugin_sys/tests/c/probe.c, ./crate/sdk/plugin/Cargo.toml, ./crate/sdk/plugin/src/lib.rs, ./crate/sdk/plugin/src/env.rs, ./crate/sdk/plugin/src/convert.rs, ./crate/sdk/plugin/src/error.rs, ./crate/sdk/plugin/src/entry.rs, ./crate/sdk/plugin/src/arena.rs, ./crate/sdk/plugin/src/name_li.rs, ./crate/sdk/plugin/tests/value.rs, ./crate/sdk/plugin_derive/Cargo.toml, ./crate/sdk/plugin_derive/src/lib.rs, ./crate/sdk/plugin_derive/src/export.rs, ./crate/sdk/plugin_derive/src/plugin.rs, ./crate/sdk/plugin_derive/src/field.rs, ./crate/sdk/plugin_derive/src/sig.rs, ./crate/sdk/plugin_derive/src/meta.rs
前置依赖: 0301, 0302

## 一、闭环目标

插件作者写一个普通的 Rust 函数（参数可用标量、结构体、元组、借用字符串或值透传），加一行 `#[export]` 并在 `#[plugin]` 模块里登记，页面 JS 通过 ESM 按需导入即可调用。转换不多做堆分配，结构体字段键在 V8 侧驻留缓存，编译期同步吐出函数元数据供 0309 生成纯 JS JSDoc 存根。

## 二、核心设计与规范要求

1. `Env<'scope>` 是一次调用的上下文，带生命周期标记。它只能来自入口，借用值（`&str`）因此出不了这次调用。`Env` 是 `Copy` 的薄封装：一个 `web0_pl_env_t` 与一张 `'static` 的宿主表。

2. 转换有三个 trait：`FromJs<'scope>`（JS 到 Rust，带 `ALLOWS_MISSING`，`Option` 置真）、`ToJs`（Rust 到 JS，返回 `Result<Slot, JsError>`）、`JsType`（给出标签与错误消息里的类型名）。两个转换方法都是 `unsafe fn`：槽必须是宿主为这次调用填好的，或本 crate 从这样的槽做出的；这样手写的 `impl` 不能凭一个自造的槽（含任意的 `str`/`buf` 指针）让安全代码读写任意内存。derive 与宏生成的调用都在 `unsafe {}` 里，约定写在 trait 的 `# Safety` 上。内置实现：

   - 布尔、`i32`/`u32`/`i64`/`u64`/`f64`：先判标签再取值，值域由宿主封送时检查。
   - `String`（拷贝）、`&'scope str`（借用宿主在整次调用里持有的字节，零拷贝）。
   - `Option<T>`：空槽是 `None`，`None` 返回空槽，宿主读成 `undefined`。
   - 元组 `(A, B)`、`(A, B, C)`、`(A, B, C, D)`：定长 JS 数组，与 `./skill/js.md` 的多值解构返回一致。
   - `Vec<T>`：JS 数组。`FromJs` 先读 `length`，再按下标逐个转换；空洞与 `null` 由 `T` 决定（`Option<T>` 收空槽，其余报缺失），超过 `1 << 20` 个元素拒绝。`ToJs` 的同一个上限也在建立数组前检查。
   - `Value<'scope>`：`web0_pl_value_t` 原样透传，非空槽才收。
   - `Rest<T>`：末尾参数收下多传的参数，与末尾 `Vec<Value>` 等价；`Rest` 的标签是 `value`。

3. `#[derive(FromJs, ToJs)]` 给结构体生成逐字段转换，字段名即属性名，`#[web0(js_name = "...")]` 可改名；空名或含零的名字在展开时拒绝。字段键用每个字段一个 `static OnceLock<u32>` 缓存宿主驻留的 id，`Env::key_cached` 只缓存成功（非 0）的 id，失败的下一调用再问；`FromJs` 同时给出 `JsType`（`value` 标签），所以结构体两个 derive 一起用。

4. 宿主表追加第二组（0303），顺序如头文件：`key_intern`、`obj_new`、`obj_get`、`obj_set`、`arr_new`、`arr_get`、`arr_set`、`throw_error`。`key_intern` 的 id 按进程稳定（`base::Lock` 下的表，从 1 开始，0 不是键）；每个 `PluginContext` 用 `v8::Global<v8::String>` 缓存本 isolate 的键，`Release`（以及弱回调里的析构）逐条 `Reset`，所以上下文来来去去不会堆下永生的句柄。`obj_get`/`arr_get` 读的是**自有属性**（`HasOwnProperty` 再 `Get`），原型的成员不算字段，数组的空洞与越界都是空槽；`obj_set`/`arr_set` 用 `CreateDataProperty` 建自有数据属性，不走 setter，`__proto__` 只是普通字段，改不了原型的链。`CreateDataProperty` 返回 `Just(false)` 时报 `WEB0_PL_ERR_ARG`，抛了异常报 `WEB0_PL_THROW`。`throw_error` 按种类抛 `Error`/`TypeError`/`RangeError`，自定义类名写成错误的 `name`，可选 `code` 写成属性。

5. 标签驱动：标量的参数标签就是它自己的类型，宿主按标签一次封送进槽；结构体、元组、`Vec` 与透传值的标签是 `value`，由插件侧经宿主的驻留键读写属性。

6. `#[export] fn add(a: u32, b: u32) -> u32` 生成：

   - 原函数；
   - 包装入口 `__web0_entry_add(*mut Env, *const Slot, u32, *mut Slot) -> Status`：读槽、调函数、写回返回槽；返回 `Result` 时 `Err` 经 `?` 变成异常，入口用 `throw_error` 抛出后返回 `THROW`；
   - 描述符 `__WEB0_FN_ADD`（名字、参数标签数组、参数名数组、返回标签、入口、ABI 版本与长度）；
   - 参数名表 `NameLi<N>`（`*const c_char` 的表包一层并 `unsafe impl Sync`，静态才可共享；构造函数是 `unsafe`，只有宏在 `unsafe` 块里建它）。
   `#[export(js_name = "...")]` 改名，`#[export(fast)]` 编译期断言参数与返回值都是 `Fast` 的标量（`()` 除外；0307 的 Fast API 入口本卡还不追加），`#[export(skip)]` 不导出。

7. 稳定登记（不用链接器分布式切片）：两种显式写法，均由 `#[plugin]` 生成导出的 `web0_plugin_main`、登记函数与描述符表：
   - 单模块内联：`#[plugin(name = "math")] mod api { #[export] pub fn add(...) }`；
   - 多模块拆分：`#[plugin(name = "math", fn_li = [math::add], const_li = [consts::MODE_PET])] mod api;`。
   Rust 的宏命名空间里一个名字不能同时是属性宏与 `!` 宏，所以第二种由卡片原文的 `web0_plugin::plugin!(...)` 改为模块属性；数值常量只进元数据，ESM 侧的导出留给 0309。

8. 编译期元数据：过程宏读到环境变量 `WEB0_META_OUT` 时，把函数名、参数名、Rust 类型、文档注释与常量按制表符分隔的记录追加到该文件（`fn\t插件\t名字\t参数\t返回\t注释`、`const\t插件\t名字\t路径\t`）。写不进去是编译错误，不会静默少一条记录。`fn_li` 写法只知道路径，记录里没有签名。名字在展开时校验：函数与字段的 `js_name` 非空且不含零，插件名以 `[a-z_]` 开头、其余是 `[a-z0-9_]`，与宿主的模块名规则一致；不合法的写法由 `compile_fail` doctest 覆盖。

9. `JsError` 带种类（`Error`、`Type`、`Range`、`Custom`）、消息、可选数值 `code` 与自定义类名，实现 `std::error::Error`；`From<&str>`、`From<String>`、`From<io::Error>` 与 `JsError::from_error` 把别的错误转成它。`std::error::Error` 的泛型 `From` 与核心库的 `From<T> for T` 冲突，所以不提供泛型实现。

10. 入口在 `#[cfg(panic = "unwind")]` 的构建里包 `catch_unwind`，panic 转成 `Error("the plugin panicked")`；`panic = "abort"` 的构建没有这层。

11. 参数：缺少的声明槽是 `NONE`，`Option<T>` 得 `None`，必填类型报 `TypeError("add: the argument \"a\" is missing")`；类型不符报 `TypeError("add: the argument \"a\" wants number, got string")`（宿主侧消息同形，越界是 `RangeError("... is out of the range of i32")`）；多出的槽是 `TAG_VALUE`，由末尾 `Rest<Value>`/`Vec<Value>` 收下，没有 rest 的参数直接忽略。

12. `web0_plugin` 只依赖 `web0_plugin_sys` 与 `web0_plugin_derive`，不依赖 serde 与 tokio；回调擦除一律用泛型单态化加 `void*`，没有 `dyn`。返回值里的 `String` 在入口返回前会被宿主拷走，所以 `ToJs for String` 把字节放进线程局部的保留区；`&str` 直接指向借用。保留区按**调用帧**归还：只有最外层调用开始时放掉上一次的字节，嵌套调用（getter 或 proxy trap 又调回插件）不放外层还在用的字节；`arena::enter()` 在 `catch_unwind` 的闭包内，借用的失败不会跨过 `extern "C"` 边界。

13. 宿主侧封送统一在 `plugin_env.cc`（`SlotFromValue`/`ValueFromSlot` 的标签与错误消息），`plugin_context.cc` 只负责调用路径；`web0_pl_value_t` 是本构建下 local handle 的内部表示（`v8::internal::ValueHelper`，direct handle 关时是槽地址），`web0_plugin.h` 保持“一个机器字”的约定。

14. 登记表只在任何上下文出现之前写：`PluginHost` 用原子计数记活着的 `PluginContext`，`Load` 在 `base::Lock load_lock_` 里完成“数上下文 + 追加插件”这一个临界区，`ContextCreated`/`ContextDestroyed` 在同一把锁里加减计数；`Load` 见到大于 0 就拒绝并记日志，渲染线程读到的表不会再动。`Find`、`RegisterFn`、`RegisterObj` 各用一张 `name`/`type_id` 到下标的 map，查重与查找不再线性扫描，向量仍按原序保存（`v8::External` 指向其中的函数）。

15. 宿主的槽数据（`str`/`buf` 的字节）按调用帧保留：每次调用在入口记下两张表的长度，退出时缩回；嵌套调用只释放自己加的部分。参数、属性读取与返回值的字节因此都活到本次调用结束。

16. `i64`/`u64` 的返回：在 ±2^53（无符号为 2^53）以内返回 JS number，超出返回 BigInt，与入参侧一致；边界由编译期 `static_assert` 与 `tests/value.rs` 的两侧取值核对。

17. 参数、属性与元素的错误消息惰性生成：封送只带 `Place`（函数与参数名、key id、下标），值不合标签时才拼字符串，成功路径不分配；`Vec` 的每次元素读取不再造 label。

18. `web0_plugin_main` 在写表之前先看 `struct_size` 覆盖不覆盖 `plugin_name` 与 `register_fn`（与 C 参考插件相同的门），不够就 `ERR_ABI` 且一个字不写；`struct_size` 先夹到 `sizeof(web0_pl_plugin_t)`。

19. 文本统一：宿主与 SDK 的类型名不带冠词（`number`、`boolean`、`string`、`buffer`、`resource`、`object`、`array`）；`WEB0_PL_ERR_ABI` 有自己的消息（"the plugin and this client do not share an ABI"），不再落进“the plugin failed: 2”。`value` 标签收到别的 JS 形态时，宿主抛带期望/实际类型的 `TypeError`（如 `the property "x" wants object, got number`），宿主只拒绝而未解释时 SDK 退化成同形的 `TypeError`。

## 三、测试

- `cargo test -p web0_plugin`：`tests/value.rs` 用假宿主演完整条路径——`u32`/`i32`/`bool`/`i64`/`u64`（含 ±2^53 两侧与 `u64::MAX` 的槽往返）、`f64` 的 NaN/±Infinity/-0、`Option`、空串、字符串（含 `&str`）、元组（返回值与参数）、结构体（含 `#[web0(js_name)]` 与驻留键、`Option` 字段）、`Rest<Value>`/`Vec<Value>` 的 rest、`Vec` 参数与返回、数组空洞与 `null` 元素、超限（两侧）、缺参、类型不符、`value` 标签形态不对、`Result` 的 `RangeError` 与 `code`、panic 转异常；并核对生成的描述符（标签、参数名、入口）、`web0_plugin_main` 的登记表与“表短到放不下 `register_fn` 就 `ERR_ABI`”；三个 `compile_fail` doctest 覆盖空的 `#[export(js_name)]`、空的 `#[web0(js_name)]` 与不合法的插件名。`tests/fn_li.rs` 走 `fn_li`/`const_li` 写法，核对登记与入口。BigInt 入参在槽上与 `i64` 相同，用超出 2^53 的值覆盖。
- `cargo test -p web0_plugin_derive`：元数据记录的函数行（名字与注释逐字比对）、失败即报错与追加写入。
- `cargo test -p web0_plugin_sys`：bindgen 逐类型比对大小、对齐、偏移与常量；C99/C++ 编译头文件；C 插件跑通握手、登记、参数名与入口调用。
- `web0_plugin_host_test`：加载 `web0_example.so`，断言三个函数（含一个 `struct_size` 只到 `entry` 的旧描述符，其参数名必须为空）、参数标签与参数名，并直接调用 `add` 的入口得到 42。
- 未做：真实 V8 下经 `__web0Bind` 的端到端用例（两数相加、元组返回、结构体参数、抛异常、panic）。这需要把 `plugin_context.cc`、策略与 Rust 策略库一起链进测试目标，按三层测试留给 0309 的插件工具链；`plugin_context.cc` 的调用路径已随 `web0:web0` 构建并可手工验证。
- 复核后留下的后续项：`OnWeak` 直接 `delete` 而不走 `Release`/`context_destroyed`（worker 上下文的已知问题，归 0304）；18/19/20/24/26 的措辞与易用性、derive 按名字判断的细节、`host_check` 状态夹具的空指针检查等。

## 四、相对参考路径

- `./engine/src/v8/include/v8-value.h:137`
- `./engine/src/v8/include/v8-value.h:147`
- `./engine/src/v8/include/v8-value.h:470`
- `./engine/src/v8/include/v8-primitive.h:231`
- `./engine/src/v8/include/v8-primitive.h:522`
- `./engine/src/v8/include/v8-persistent-handle.h:45`
- `./engine/src/v8/include/v8-exception.h:34`

## 五、验收标准与执行命令

- `cargo test -p web0_plugin -p web0_plugin_derive -p web0_plugin_sys` 全绿（27 + 1 + 2 + 5 个测试）。
- `./test.sh` 全绿（129 个 Rust 测试、73 个 JS 测试）。
- `./sh/clippy.sh` 无警告。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过，`web0_plugin_host_test` 全绿。
