# 0311 SDK、快速调用与插件宿主审查修订

目标包: embed, web0_plugin, web0_plugin_sys, web0_plugin_derive, web0_plugin_example
目标文件: ./embed/plugin/fast_call.cc, ./embed/plugin/fast_call.h, ./embed/plugin/plugin_env.cc, ./embed/plugin/plugin_env.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_host.h, ./embed/plugin/builtin.cc, ./embed/plugin/handle.cc, ./embed/plugin/handle.h, ./embed/plugin/handle_test.cc, ./embed/plugin/callback.cc, ./embed/plugin/callback.h, ./embed/plugin/async_task.cc, ./embed/plugin/async_task.h, ./embed/plugin/buffer.cc, ./embed/plugin/buffer.h, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/v8_test.cc, ./embed/plugin/v8_util.h, ./embed/plugin/process_id.h, ./crate/sdk/plugin/src/entry.rs, ./crate/sdk/plugin/src/env.rs, ./crate/sdk/plugin/src/function.rs, ./crate/sdk/plugin/src/host.rs, ./crate/sdk/plugin/src/convert.rs, ./crate/sdk/plugin/src/buffer.rs, ./crate/sdk/plugin/src/task.rs, ./crate/sdk/plugin/src/error.rs, ./crate/sdk/plugin/src/lib.rs, ./crate/sdk/plugin/Cargo.toml, ./crate/sdk/plugin/tests/value.rs, ./crate/sdk/plugin_sys/src/lib.rs, ./crate/sdk/plugin_derive/src/export.rs, ./crate/sdk/plugin_derive/src/sig.rs, ./crate/sdk/plugin_derive/src/plugin.rs, ./crate/sdk/plugin_derive/src/fast.rs, ./crate/sdk/plugin_derive/src/resource.rs, ./crate/sdk/plugin_derive/src/field.rs, ./crate/sdk/plugin_derive/tests/fast/has_no_arguments.stderr, ./crate/sdk/plugin/README.md, ./crate/sdk/plugin/README.mdt, ./crate/sdk/plugin/i18n/zh/README.md, ./crate/dev/plugin_example/src/lib.rs, ./crate/dev/plugin_example/Cargo.toml
前置依赖: 0307

## 一、闭环目标

主控在本卡落地前已重写 `embed/plugin/fast_call.cc`（同签名串号、快慢转换不一致、绑定 kAllow、注册无锁四个问题已修，宿主快速集收窄，见第 1 条的现状），本卡按新语义收口其余条目，并补上重写带来的新缺口：derive 的 `fast_sig` 仍对宿主快速集之外的签名生成快速入口，「`#[export(fast)]` 的强制断言」名存实亡——先对齐（第 1 条），再逐项放开（第 2 条）。SDK 的谎报身份、缺防护的跨 ABI drop、过程宏的静默失败与宿主的 spawn_blocking 修掉；随后把死代码、重复逻辑与规范细节一次清掉，新建 `embed/plugin/v8_util.h` 与 `embed/plugin/process_id.h` 两个仅头文件的公共工具。窗口侧（BuiltinCall、host_service、窗口、托盘）的条目在 1307，与本卡共享 `plugin_context.cc` 一个文件（0311 在前）；script/ 开发台在 0312，与本卡共享 `plugin.rs` 与 `export.rs`（0311 在前）。

## 二、核心设计与规范要求

宿主快速集现状（主控重写后的 `embed/plugin/fast_call.cc`，`ArgOf`/`RetOf`）：进参 i32/u32（带 `kEnforceRangeBit`，弃用告警在函数内局部压制，注释写明去向）/f64，返回 void/i32/u32/f64；bool、字符串、i64/u64 一律慢路径；签名不在集合内的函数照常注册、只走慢入口；零参、超参、方法带快速入口三类结构性谎报在 `plugin_host.cc` 的 `ReadFunction` 尾门拒载并打日志；注册全程在 `plugin_host.cc` 的 `load_lock_` 下；宿主表是 `plugin_env.cc` 的进程唯一指定初始化表，`fast_env_of` 总在，`FastOf` 不再对它做条件绑定。

正确性（按严重度排序）：

1. `fast_sig` 与宿主快速集不对齐，`#[export(fast)]` 的强制断言名存实亡（第一步，先做）：`crate/sdk/plugin_derive/src/fast.rs` 的 `fast_sig` 仍对 bool（`Form::Bool`）、`&str`（`Form::Str`）、i64/u64/isize/usize（`Form::I64`/`Form::U64`）生成快速入口；宿主把这些标签整条降慢（`ArgOf` 返回 nullopt），生成的入口永不被调——`#[export(fast)]` 对这些签名不再保证快路径，普通 `#[export]` 还会白白生成死入口。窄整数（i8/i16/u8/u16）骑 I32/U32 form，描述符标签即 TAG_I32/TAG_U32，宿主收，保留。改法：`fast_sig` 对 Bool、Str、I64、U64 四种 form 返回 Err，文案写明「宿主快速集只收 i32/u32/f64 进参与 void/i32/u32/f64 返回，该签名在宿主侧走慢路径」；`export.rs` 的 `expand` 已把 `fast_sig` 的 Err 变成 `#[export(fast)]` 的编译错误（"the function takes no fast entry: …"），无需新机制。同步：`fast.rs` 单测的集合断言、plugin_derive/tests/fast/ 的 trybuild 快照（bool、i64、&str 各一个编译错用例）、`crate/sdk/plugin/README.md` 与本卡的「当前快速集」（第 18 条）。
2. 第二步：逐项放开快速集。前提是第 1 条合拢；每放开一种都是「宿主 `ArgOf`/`RetOf` 与 `fast_sig` 同时放开」，并各配一组快慢对拍（同签名同参数，经优化与非优化两条路径结果一致）：
   (a) Latin-1：`crate/sdk/plugin/src/entry.rs` 的 `fast_text` 现按 UTF-8 校验 V8 单字节串的字节，含 U+0080..U+00FF 的合法串在优化后抛 "the string is not UTF-8"，未优化时成功。改法：字节全小于 0x80 直接成 str，否则按 Latin-1 转码进 arena；宿主 `ArgOf` 收 TAG_TEXT（kSeqOneByteString，engine/src/v8/include/v8-fast-api-calls.h 支持）。对拍：含 U+00A0 的串两条路径结果一致。
   (b) 整数：宿主现以 `kEnforceRangeBit` 压制截断（`fast_call.cc` 的 `ArgOf` 加 `#pragma clang diagnostic`）。改法：I32/U32 标签改 kFloat64 传 double，入口内判整与判界后转换，越界经 options 的 isolate 抛 TypeError/RangeError（`entry.rs` 的 `fast_run` 已走 `env.throw`），去掉 `kEnforceRangeBit` 与告警压制。对拍：3.5、2^31、-1 对 u32。
   (c) BigInt：engine/src/v8/src/compiler/turboshaft/fast-api-call-lowering-reducer.h 的 kEnforceRange 分支以 TryTruncate…Checked(handle_error) 模式支持越界回退慢路径；BigInt 进参分支落地前按同一文件核对是否同样回退。确认回退才让 `ArgOf` 收 TAG_I64/U64（kBigInt），否则保持剔除并在 README 写明 wrap 语义。对拍：越界 BigInt 两条路径一致（回退成立时）。
   (d) bool：V8 的 kBool 进参取任意值真值，入口拿到 bool 后无法恢复严格性；以 kV8Value 传参可判 `IsBoolean` 但已不是快路径的意义。结论倾向：bool 长期留在慢路径并写明；除非对拍显示 kV8Value 方案可接受。

### 第二轮审查：快速调用与 V8 测试台（第 32-39 条）

32. V8 测试台的快入口断言空转：`crate/dev/plugin_example/src/lib.rs` 的 `heat`（约 233 行）在函数体里自增 `HEAT_CALLS`，而快慢入口跑的是同一个函数体；`slow_calls` 数的是另一个函数 `heat_slow`（约 248 行）的 `SLOW_CALLS`。`embed/plugin/v8_test.cc` 的 `FastEntryHit`（约 494-518 行）的 `fast_calls() > 0`、`fast + slow == 10000`、`slow < fast` 在完全没走快路径时同样成立。改法：在 `crate/sdk/plugin/src/entry.rs` 的 `fast_run` 里加一个只在测试夹具打开的计数——新增 Cargo feature `fast_count`（默认关，生产构建零成本），`#[cfg(feature = "fast_count")] static FAST_ENTRIES: AtomicU64`，在 `raw_env` 非空、进入 `f` 之前自增；导出 `#[doc(hidden)] pub fn fast_entries() -> u64` 与 `fast_entries_reset()`。`crate/dev/plugin_example/Cargo.toml` 对 `web0_plugin` 打开该 feature；`plugin_example` 导出 `fast_entries()`，`reset_calls()` 清零它。测试改为 `EXPECT_GT(demo.fast_entries(), 0)`、`EXPECT_LE(..., 10000)`，并在 `heat_slow` 的慢对照后断言 `fast_entries()` 不增长；函数体的 `fast_calls() == 10000` 保留。测试：`web0_plugin_v8_test` 的 `FastEntryHit`。

33. `heat2` 被当作快入口用例：`plugin_example` 的 `heat2`（约 240-243 行）是 `#[export(fast)] pub fn heat2(a: u64) -> u64`；宿主 `fast_call.cc` 的 `ArgOf` 不收 64 位整数，描述符到 `ReadFunction`/`FastOf` 只留慢入口。第 1 条落地后 `fast_sig` 对 u64 返回 Err，`#[export(fast)]` 会直接编译失败；`v8_test.cc` 约 519-521 行的注释还称「the fast entry of the asserted heat2」。改法：改回 `#[export]`，`v8_test.cc` 的注释改成「64 位 BigInt 走慢入口，这里钉的是 clone 语义」；严格相等的断言保留。测试：`web0_plugin_v8_test` 的 `heat2(1152921504606846976n) === 1152921504606846976n`。

34. `forget_channel` 的累计值断言依赖测试顺序：`v8_test.cc:409` 是 `EXPECT_EQ(1, demo.forget_channel())`；`forget_channel`（`plugin_example` 约 302-310 行）返回累计的 `CHANNEL_DROPS`，前面任何用例建过或丢过通道都会改变它。改法：测试先用 `demo.channel_drops()` 取基线 `before`，调 `forget_channel()` 后断言 `demo.channel_drops() == before + 1` 且返回值等于 `before + 1`；产品不改。测试：`web0_plugin_v8_test` 的 `ChannelRoundTrip`。

35. `fast_env_of` 的缺省分支不可达：`fast_call.cc` 的 `FastOf`（约 180 行）有 `if (PluginHostTable()->fast_env_of)`；`PluginHostTable()` 是 `plugin_env.cc` 的进程唯一指定初始化表，`fast_env_of = &FastEnvOf` 总在，false 分支没有任何路径能到，也没有测试夹具能造出来。改法：删这个条件，`FastOf` 在签名检查通过后无条件挂 `c_fn`；头里保留字段供 SDK 的 `fast_run` 读。不补「缺省降级」用例（该分支本就不存在），也不加可注入的宿主表。测试：既有的 `PluginFast.AnEntryWhoseTagsTheHostTakesGetsABindingOfItsOwn` 覆盖绑定。

36. `ReadFunction` 尾门没有用例：`plugin_host.cc` 的 `ReadFunction`（约 55-125 行）在 `fasted` 时调 `FastOf`，`FastOf` 拒绝零参、方法、超参的谎报，整条注册失败；测试只直接调 `FastOf`（`plugin_host_test.cc` 的 `ALieAboutTheShapeRefusesTheEntry`），`RegisterFn` 层没有回归。改法：把 `ReadFunction` 的声明提到 `embed/plugin/plugin_host.h`（内部头，不是公开 ABI），测试直接调用：零参加 `fast_entry`、方法加 `fast_entry`、`argc = WEB0_PL_MAX_ARGS + 1` 都返回 false，合法描述符返回 true。测试：`plugin_host_test.cc` 新增 `PluginFast.ReadFunctionRefusesALyingFastTail`。

37. `FastOf` 的死检查：`fast_call.cc` 开头的 `!desc || !fn`、`desc->argc > WEB0_PL_MAX_ARGS`、`!desc->arg_tag_li` 三项在调用方 `ReadFunction`（约 58-70 行）已经查过；只有 `argc == 0` 是 `ReadFunction` 允许、`FastOf` 拒绝的策略，保留。`InfoLi()` 的构造在第 35 条删掉门控后自然只在会绑定时发生。改法：删三个死检查，`argc == 0` 的注释保留。测试：现有用例全绿。

38. 命名与常量表一致性：`plugin_host.h` 的 const `FindMethods`（约 93 行）没有调用方，两处调用（`handle.cc` 约 102、456 行与测试）都解析到非 const 重载——已在本卡第 23 条的死代码清单里，这里核实并删；`plugin_host.cc` 的 `ArgumentTagOkay`（约 48-51 行）也校验返回标签（`ReadFunction` 约 82-84 行），名字与用途不符；`builtin.cc` 的 `kWindowConstantLi`（约 77-89 行）与 `kWindowExportLi`（约 52-62 行）手工各写一遍常量名，没有一致性校验。改法：删 const 重载；`ArgumentTagOkay` 改名 `ValueTagOkay`；在 `builtin.cc` 两张表之后加 `constexpr` 检查并用 `static_assert`：每个常量名在导出表里恰好出现一次、`cap == 0`、`caller == (kCallerMain | kCallerPage | kCallerWorker)`。`IsExportName` 不拒绝 JS 保留字：表是编译期字面量、没有运行期输入，加保留字表是防御式编程，判不做；`off` 要 `win:read`（写窗口不需要）的注释补在 `builtin.h` 的 `kCapWinRead` 说明旁。测试：编译期断言即回归；`PluginBuiltin` 的现有用例保持。

39. 测试强度三项：`plugin_host_test.cc` 的 `TheCloseOfAWindowEmitsClosedThenDrops`（约 1516-1533 行）只断言两个待跑任务与 drop 次数，没断言先 `closed` 后 drop、也没断言 kind；`ThePresetsExpandIntoTheirShapeBits`（约 2049-2083 行）用 `shape | shape_have` 与期望比较，两者互换也能过；`GcDropsWrappers`（约 458-482 行）断言 `ExternalMemoryAccounter == 0`，是进程级绝对值，前面的用例留下一个字节就失败。改法：关闭用例在 drop 回调里检查 `g_last_kind == WEB0_PL_EVENT_CLOSED`（drop 在 closed 之后才跑），并断言 `g_delivered == 1`；预设用例对 `shape` 与 `shape_have` 分别断言，FULLSCREEN 与 PET 都拆开；GC 用例先取 `before`，两次 GC 后断言回到 `before` 而不是 0。测试：上述三个用例。
3. env 槽为 0 时静默回零：`crate/sdk/plugin/src/entry.rs` 的 `fast_run` 在 raw_env 为 null（上下文已关或 isolate 上无上下文）时返回 zero 且不抛，「调用成功但结果是 0」；唯一防线是「主 isolate 不绑插件函数」的口头约定（注释自述）。改法：把约定落成注册期断言——`plugin_env.cc` 建 PluginContext 时断言当前 isolate 不是主脚本 isolate，`fast_run` 的注释同步为「注册期已保证」。
4. `FastEnvOf` 取 GetCurrentContext 作 env（`fast_call.cc` 的 `FastEnvOf`）：交叉调用时拿到调用方上下文的 env 而非函数所属上下文，A 关闭后（`is_closed()` 检查回 null）经当前上下文为 B 的调用可绕过 A 的关闭检查（可达性为推测）。改法：env 归属改绑在 FunctionTemplate 的 data 或内字段上；至少补真实 V8 用例钉住行为并写明。
5. spawn_blocking 拒投答 OK：`embed/plugin/plugin_env.cc` 的 `SpawnBlocking` 在 `PostTask` 失败时 `task->DropNow()` 后返回 `WEB0_PL_OK`，任务永远不跑。改法：拒投时不调 DropNow、直接回 ERR_STATE，让插件按契约自己释放。
6. 四个跨 ABI 的 drop 回调缺 panic 防护：`crate/sdk/plugin/src/env.rs` 的 `closure_drop`、`function.rs` 的 `call_drop` 与 `emit_drop`、`plugin_derive/src/resource.rs` 宏生成的资源 drop；同 crate 其余五处都走 `entry::guarded`。单进程里 panic 就是客户端崩溃。统一补 guarded。
7. `CallerKind::Unknown` 谎报身份：`crate/sdk/plugin/src/host.rs` 的 `to_sys` 把 Unknown 写成 CALLER_HOST 回传宿主。宿主目前从登记表重填身份所以无害，但 SDK 不该谎报：`caller_raw` 遇 Unknown 返回 `HostError::abi()`。
8. SCALAR_LI 与 SDK 实现脱节：`plugin_derive/src/sig.rs` 的 `SCALAR_LI` 15 条含 i128/u128/f32，`convert.rs` 未实现（`narrow_scalar` 已补 i8/i16/u8/u16/isize/usize，映射 TAG_I32/TAG_U32/TAG_I64/TAG_U64），未实现时的报错落在宏展开内部的 trait bound。改法：SCALAR_LI 去掉 i128/u128/f32，解析处直接报「用 u64 或 i64」「用 f64」一类的可读错误，README 的「各宽度整数」按实际支持集合改写。
9. `#[plugin]` 模块的内层属性被重组：syn 3 的 ItemMod 解析把模块体内层属性并进 `ItemMod.attrs`，`plugin.rs` 的展开把 `#(#attrs)*` 放在 `mod` 之前——内层属性落到外层作用域：模块不在文件开头时编不过，在开头时属性静默挂到外层。改法：内层属性进模块体，或显式报错。
10. fn_li 与模块内 `#[export]` 并存时模块内函数不注册但元数据照写：`plugin.rs` 的 fn_li 分支只为 fn_li 路径发描述符与 name-only 记录，而模块内 `#[export]` 的 `meta::fn_record` 照发——JSDoc 存根出现运行时不存在的函数。至少报错。
11. `#[export]` impl 写在 `#[plugin]` 模块外静默失败：`plugin_derive/src/export.rs` 的 `expand_impl` 生成入口、存根与 `meta::method_record("")`，但注册只走 `#[plugin]` 模块内的 `__web0_method_li`，没有任何注册路径。报错或自动并入模块，二选一并写明。
12. `#[export(fast)]` 与 skip 同用时断言被吞：`export.rs` 的 `expand` 的 skip 分支提前返回，未查 `attr.fast`。改法：skip 分支前先校验 fast 并报错。
13. fast.rs 的类型判定只取路径末段标识符：`scalar_form`/`exact_form`/`str_of` 用 `segments.last()`，用户自定义 `struct f64;` 被误判为标量。改法：同时要求 `path.segments.len() == 1`。
14. arg_error 不查 is_pending：`crate/sdk/plugin/src/entry.rs` 的 `arg_error`（约 196 行），照 `ArgLi::at` 的同一分支加 is_pending 检查。
15. plugin_env.cc 的三条既有告警：thread_local std::string 两条（约 1100 行 origin、1499 行 message，保存借用文本）的 exit-time destructor，与 `arg_li[at]` 的 unsafe-buffer（约 1588 行）。仓库口径是默认构建零告警：thread_local 改定长缓冲或等价无析构存储；`arg_li[at]` 用本文件既有的 UNSAFE_BUFFERS 宏。

可延后（清理与规范，先修正确性）：

16. SDK 小项：RunOnUi 闭包 panic 时 UI 线程写的具体错误被丢弃（host.rs，现只答笼统的 "the task of the UI panicked"）；未知窗口事件种类被当成 Moved（host.rs 的 `_ => WindowEventKind::Moved`）；JsError 缺表达「宿主已抛」的公共构造（error.rs 的 `pending` 是私有字段，ErrorKind 无 Throw 变体）；env.rs 与 entry.rs 的 `set_host` 缺 `#[doc(hidden)]`；`entry::main` 重复清零宿主已清零的表。
17. handle.h 的 `Take` 注释与实现不符：注释称取走后「the slot is closed」，实现只把 data 置空、不置 closed（读 closed 的三处行为等价）。改注释。
18. `#[derive(ToJs)]` 不生成 JsType impl（只有 FromJs derive 生成）：「只出不进」的缓冲形状要手写三行 JsType，1505 的 CpuBuf/AllBuf 遇到。改法：让 ToJs derive 也补 JsType，或在 README 写明约定。（未核实，落地前先确认 derive 现状。）
19. 快路径的平台限制与当前快速集写进 README（与第 1 条的合拢同步成一节）：参数 i32/u32/f64、返回 void/i32/u32/f64；bool、字符串与 64 位整数无自动快路径；Apple arm64 上超过 8 个 C 参数、32 位目标 i64/u64 返回时 V8 弃用快路径（WEB0_PL_MAX_ARGS=32 的上限与此的差距一并写明）。
20. fast.rs 的 scalar_form 与 exact_form 两张近表合并。
21. fast_run、fast_text 仅生成代码使用却公开导出（entry.rs），加 `#[doc(hidden)]`。
22. plugin_derive/tests/fast/has_no_arguments.stderr 的报错文案嵌套重复，改文案并同步 stderr。
23. 死代码：BufferTable::Pinned（buffer.h/buffer.cc，仅 handle_test.cc 用）、AsyncTable::size（async_task.h）、ChannelTable::size（callback.h）、JsError::from_error（error.rs）、plugin_sys 的 unsafe impl Sync（类型带运行时才填的 data 指针，进不了 static）、callback.cc `ChannelTable::Add` 的 emplace 失败分支（不可达）、handle.h `WrapperTemplate` 未读的 context 参数、plugin_host.h `FindMethods` 的 const 重载。删除或写明保留理由。
24. SDK 与宏去重：Call 与 RunOnUi 的 poll 尾部及两个 Drop（host.rs）；task.rs 与 function.rs 的等待状态；wrong 两份（convert.rs、buffer.rs）；MAX_EXTERNAL_BYTES 校验两份（env.rs、handle.rs）；「OK 且槽是 TAG_VALUE」的校验多处（env.rs）；export.rs 的 expand 与 method_tokens 各写一遍 tag、参数名、绑定与 FnDesc；type_ident 两份（export.rs、plugin.rs）；找属性三套写法（export.rs、plugin.rs）。
25. 宿主去重：callback.cc 的 `RunChannelTask` 内联了 `Unqueue` 的同一个 remove_if，抽公共。
26. 公共头建立（本卡侧）：新建仅头文件的 embed/plugin/v8_util.h（StringOf/TextOf 与抛异常变体的合集），迁移 plugin_env.cc 与 handle.cc 的份；embed/client 侧由 0209 迁移、plugin_context.cc 侧由 1307 迁移。新建 embed/plugin/process_id.h（进程内 id 计数器三份的合集），迁移 callback.cc 与 async_task.cc 的份；host_service.cc 的份由 1307 迁移。仅头文件不登记 BUILD.gn（BUILD.gn 已从本卡目标文件移除；确需登记时先做 0108 的 BUILD.gn 条目）。
27. 状态码到异常的阶梯两份合一：helper 放 v8_util.h，迁移 plugin_env.cc 的 ClosureCall 侧；plugin_context.cc 的 RunEntry 侧由 1307 迁移。
28. 规范细节：sig.rs 的 FnSpec.args 改 arg_li；function.rs 的 MAX_CALL_ARGS 按 rust.md 的命名口径核对；async_task.h 的注释与实现不符（空 runner 时结算的是 CallFuture，不是表）改正；KeyTable 每个键存两份（plugin_env.cc）改单份或写明。
29. 文档：crate/sdk/plugin/README.md 的依赖清单补 thiserror（Cargo.toml 已有）；README.mdt 与生成结果差一行，重跑 `bun x mdt`；i18n/zh/README.md 同步。
30. 0307 的零参理由勘误：0307 卡面表格写「快速入口恒收接收者与 options……零参无可图」，依据不实（engine/src/v8/include/v8-fast-api-calls.h 允许接收者加 options 的零参入口，d8 有先例）；现行「SDK 的 fast_sig 拒绝零参、宿主把零参快速描述符当结构性谎报拒载」是一致且故意的策略，counter 返回 u64 这类热 getter 留在慢路径是接受的代价。把理由从「V8 不允许」改写为「SDK 与宿主的策略选择」，登记进 0307 的实现记录（不在本卡直接改 0307 卡面）。
31. 设计待定（SDK 缺口登记，先文档后设计）：(a) 没有「导出返回后仍存活、可取消的宿主侧后台任务」（spawn_blocking 是一次性、须 JS 线程 poll 的 future）；(b) async 导出里没有可跨 await 借用的资源句柄（Ref 与 Buf 过不了 'static + Send，Take 消费句柄），1305 因此用数字 id；(c) 没有可在 async 导出中跨 await 的零拷贝缓冲（PinnedBuf 非 Send），1305 的 iconSet 实际拷了两次；(d) 没有挂 v8::Private 私有槽的公开路径。结论：全部先写进 README 的已知缺口一节，接口设计拍板后开新卡；`issue/` 是设计的唯一来源，实现缺口先以文档登记；成本或风险明显不合理时在本卡写明理由并改设计文档。

## 三、测试

- `crate/sdk/plugin/tests/value.rs`：零分配断言扩到 fast_len 与 fast_narrow；env 为 0（第 3 条）；CallerKind::Unknown（第 7 条）；drop 回调里 panic 被拦（第 6 条）；spawn_blocking 拒投答 ERR_STATE（第 5 条）。宿主侧 `plugin_host_test.cc` 的断言（同签名各归各入口、谎报拒载）保持全绿；`fast_env_of` 的绑定按第 35 条不再有缺省分支。
- `web0_plugin_v8_test`：`FastEntryHit` 用 `fast_entries()` 断言快入口确实被走到、`heat_slow` 不增长（第 32 条）；`heat2` 走慢入口、BigInt 严格相等（第 33 条）；`forget_channel` 用 `channel_drops()` 的基线增量断言（第 34 条）。
- `plugin_host_test.cc`：`PluginFast.ReadFunctionRefusesALyingFastTail` 覆盖 `RegisterFn` 层的零参/方法/超参拒载（第 36 条）；`TheCloseOfAWindowEmitsClosedThenDrops` 增加 kind 与顺序断言、`ThePresetsExpandIntoTheirShapeBits` 对 `shape`/`shape_have` 分开断言、`GcDropsWrappers` 改基线增量（第 39 条）。
- `fast_count` feature 只由 `plugin_example` 打开：`cargo test -p web0_plugin_example` 与默认 feature 的 `cargo test -p web0_plugin` 都要全绿（第 32 条不在生产路径上）。
- 快慢对拍（随第 2 条逐步补，每放开一种一组）：同签名同参数在优化与非优化路径下结果与错误一致；Latin-1 一组（U+00A0..U+00FF）、整数一组（3.5、2^31、-1 对 u32）。
- `plugin_derive/tests/fast/`：bool、i64、&str 的 `#[export(fast)]` 编译错快照（第 1 条的回归）；Buf 入参的 compile_fail 用例；SCALAR_LI 报错文案的 stderr（第 8 条）；`#[plugin]` 内层属性、fn_li 与模块并存、impl 在模块外的 pass/fail 用例（第 9-11 条）；skip+fast（第 12 条）。
- `cargo test -p web0_plugin -p web0_plugin_sys -p web0_plugin_derive` 全绿；`./test.sh` 与 `./sh/clippy.sh` 零告警。

## 四、相对参考路径

- ./engine/src/v8/include/v8-fast-api-calls.h
- ./engine/src/v8/src/compiler/simplified-lowering.cc
- ./engine/src/v8/src/compiler/representation-change.cc
- ./engine/src/v8/src/compiler/turboshaft/fast-api-call-lowering-reducer.h
- ./engine/src/v8/src/api/api.cc

## 五、验收标准与执行命令

- 第 1 条合拢：`cargo test -p web0_plugin_derive` 全绿（含新的 trybuild 快照）；README.md 的快速集一节与本卡第 1、19 条一致。
- `cargo test -p web0_plugin -p web0_plugin_sys -p web0_plugin_derive` 全绿。
- `./test.sh` 与 `./sh/clippy.sh` 通过（禁 allow 绕过警告）。
- `bun script/pluginBuild.js --manifest-path crate/dev/plugin_example --out engine/out/<build_key>/plugin/demo` 产出插件，`bun script/build.js web0:web0_plugin_v8_test` 通过并全绿（第 32-34、39 条的用例；缺插件产物时整套跳过）。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过，宿主测试全绿。
- 默认构建零告警：第 15 条的三条既有告警消失。

### 甄别记录

- 删除（主控已修，不再立要求）：
  - 原 1（同签名串号）：fast_call.cc 重写为只共享 CFunctionInfo，每个 PluginFunction 按值持 `v8::CFunction(desc->fast_entry, &info->info)`；plugin_host_test.cc 三组断言已按新语义重写。
  - 原 2（快慢转换不一致）：宿主侧 kEnforceRangeBit 加 bool/字符串/i64/u64 出集合；剩余部分改写为第 2 条的两步计划。
  - 原 3（fast_text Latin-1）：并入第 2 条 (a)。
  - 原 4（绑定 kAllow）：plugin_context.cc 的绑定点已传 `ConstructorBehavior::kThrow`。
  - 原 5（i64/u64 BigInt 截断）：宿主已把 i64/u64 出集合；剩余并入第 2 条 (c)。
  - 原 8（SignatureLi 数据竞争）：注册全程在 plugin_host.cc 的 load_lock_ 下，竞争面不存在，判不成立。
- 改判：原 12（SCALAR_LI）收窄为「只去 i128/u128/f32」——窄整数已由 narrow_scalar 实现；原 22（零参依据）改判为「策略勘误而非翻案」（第 30 条）；原 13-16、19-21 按现行代码重新定位。
- 新增：第 1 条（fast_sig 对齐，主控收窄宿主快速集后的必然缺口，按主控指示排为两步）；第 17 条（handle.h Take 注释，审查清单 B1 有而原卡漏收）；第 14 条的定位核实（entry.rs 的 arg_error 无 is_pending 分支）。
- 未核实：第 18 条（ToJs derive 不生成 JsType，来自 1505 会话报告，未读 derive 现状），落地前先确认。
- 目标文件变动：移除 ./embed/BUILD.gn（仅头文件的公共工具不需要 GN 登记；确需登记时先做 0108 的对应条目）；第二轮加入 `plugin_host.cc`（`ValueTagOkay`、`ReadFunction` 声明）、`builtin.cc`（常量表断言）、`v8_test.cc` 与 `crate/dev/plugin_example`（测试夹具），以及 `crate/sdk/plugin/Cargo.toml`（`fast_count` feature）。
- 第二轮审查（plugin_host.md 的快速调用与 V8 测试台部分）：
  - 收：P1-1 → 第 32 条；P2-11 → 第 34 条；P2-12 拆成第 35 条（前半改判为删分支）与第 36 条（尾门用例）；P2-13 与 P3-20 合并为第 33 条；P3-21 → 第 37 条；P3-22 → 第 38 条（核实无调用方，并入既有第 23 条的死代码清单）；P3-23 → 第 38 条；P3-24 → 第 38 条（保留字一半不做）；P3-25/26/27 → 第 39 条。
  - 改判：P2-12 的「fast_env_of 缺省降级用例」不成立——宿主表是 `plugin_env.cc` 的进程唯一指定初始化表，`fast_env_of` 总在，分支不可达；按「不做向下兼容、禁止防御式」删分支，不造可注入的表。
  - 改判：P3-24 的「IsExportName 拒绝保留字」不成立——`IsExportName` 只作用于编译期写死的内置模块表，没有运行期输入；改为常量表与导出表的 compile-time 断言。
  - 删除：P1-1 所述「在快慢入口都计数的函数体里断言」不改产品语义，只把测试的观测点移到 `fast_run`（第 32 条）；P3-20 与 P2-13 是同一处注释，合并。
  - 与主控重写后的现状核对：`fast_env_of` 门控（fast_call.cc 约 180 行）、`FastOf` 的三项死检查、`FastEntryHit` 的空转断言、`heat2` 的 `(fast)` 注解都逐行读过；`plugin_host_test.cc` 的 `FindMethods` 两处调用都解析到非 const 重载，const 版本确实无调用方。
