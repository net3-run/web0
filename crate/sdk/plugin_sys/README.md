[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_plugin_sys

web0 插件接口的 Rust 声明，与头文件 `embed/include/web0_plugin.h` 逐字段对应。

宿主与插件之间只隔一层 C。插件是一个动态库，只导出 `web0_plugin_main` 一个符号；要宿主做的事都经宿主函数表调用，自己不链接宿主的任何符号，所以 Windows 上不需要导入库。

这里只有 `#[repr(C)]` 的类型、两张带版本号的函数表与状态码，不做安全包装。写插件用上层的 `web0_plugin`，这一层给宿主和测试用。

- [版本与长度](#版本与长度)
- [调用](#调用)
- [值与异常](#值与异常)
- [句柄](#句柄)
- [缓冲](#缓冲)
- [异步](#异步)
- [窗口与 UI 线程](#窗口与-ui-线程)
- [回调、通道与方法](#回调通道与方法)
- [内存归属](#内存归属)
- [测试](#测试)

## 版本与长度

跨边界的结构都以 `abi_version` 与 `struct_size` 开头，只在末尾追加字段，已有字段的含义不变。

一侧读另一侧的字段之前先看两件事：主版本号相同，并且对方的结构长到装得下这个字段。有一条不满足就拒绝加载。

```rust
use core::mem::{offset_of, size_of};
use web0_plugin_sys::{ABI_VERSION, AddObj, Host, OK, abi_check, field_end};

let host = Host {
  abi_version: ABI_VERSION,
  struct_size: size_of::<Host>() as u32,
  add_fn: None,
  add_obj: None,
};

let need = field_end::<AddObj>(offset_of!(Host, add_obj));
assert_eq!(abi_check(host.abi_version, host.struct_size, need), OK);
```

`host_check` 与 `plugin_check` 把这件事做完整：前者是插件对宿主表的检查，后者是宿主对插件表的检查，缺了必需的入口返回 `ERR_ARG`。

插件表的 `struct_size` 是双向的。宿主先写自己分配的字节数，插件只填装得下的部分，再回写自己填了的字节数，旧宿主加载新插件就不会写越界。

## 调用

状态码 `Status` 是一个整数：

| 常量 | 含义 |
|---|---|
| `OK` | 调用成功 |
| `THROW` | 插件抛出了异常，异常挂在上下文上 |
| `ERR_ABI` | 对方的 ABI 不同：主版本号不同，或结构缺字段 |
| `ERR_ARG` | 参数不合法：名字为空或重复、标签无效、入口缺失 |
| `ERR_CLOSED` | 值已经关闭：资源被 `own_take` 收回，或句柄已被插件丢弃（0304） |
| `ERR_BORROW` | 这次调用正借用着这个资源，独占借用会与它重名（0304） |
| `PENDING` | 这次轮询的 future 还没完成，`ret` 不动，等 waker 再轮询（0306） |
| `ERR_NOT_ALLOWED` | 调用者没有这个权限：能力模型拒绝了这次窗口操作（1302） |
| `ERR_NO_WINDOW` | 调用者没有窗口：frame 已换页、worker 同源窗口不唯一，或窗口已关 |
| `ERR_UNSUPPORTED` | 平台做不了，或不能在运行期改 |
| `ERR_STATE` | 值不在可用的状态：客户端正在退出 |

参数与返回值装在槽 `Slot` 里，由标签 `Tag` 说明联合体里是哪一种：布尔、`i32`、`u32`、`i64`、`u64`、`f64`、指针、只读字节、可写字节、UTF-8 字符串、V8 句柄或 future。

函数的统一入口：

```rust
type Entry = unsafe extern "C" fn(
  env: *mut Env,
  arg_li: *const Slot,
  argc: u32,
  ret: *mut Slot,
) -> Status;
```

宿主按函数描述符里的标签把参数一次封送进槽，入口直接读，中间没有宿主调用。`Env` 是一个 JS 上下文在它自己线程上的句柄，与上下文有关的函数都以它为第一个参数。

## 值与异常

宿主表的第二组（0303）是值、属性键与异常，都以 `Env` 为第一个参数、在它自己的线程上工作：

| 入口 | 作用 |
|---|---|
| `key_intern(env, text, len)` | 按进程驻留一个属性名，同一个文本得到同一个 id；0 表示没有 |
| `obj_new` / `arr_new` | 空对象 / 长度为 `len` 的空数组 |
| `obj_get` / `obj_set` | 按 key id 读自己的属性、写自己的数据属性（不碰原型、不走 setter）；缺失、`null`、`undefined` 读成 `TAG_NONE` |
| `arr_get` / `arr_set` | 按下标读自己的元素、写自己的数据元素，越界与空洞读成 `TAG_NONE` |
| `throw_error` | 按种类（`Error`、`TypeError`、`RangeError` 或自定义类名）抛出，带可选的 `code` |

`i64`/`u64` 槽在 ±2^53 以内封送成 JS number，超出封送成 BigInt；入参与返回同一个约定。

函数描述符末尾的 `arg_name_li` 是 `argc` 个参数名（UTF-8 C 字符串，可为 `NULL`），类型不符的错误消息用它说出是哪个参数。

## 句柄

宿主表的第三组（0304）把 Rust 的值交给 V8 的垃圾回收管理，并让插件跨调用留住 JS 的值。资源以一个包装对象过界：宿主建一个只有一个内部字段的对象，字段里是本上下文槽表的地址，JS 像普通值一样持有它，V8 回收对象时由宿主的 `drop` 释放值。槽的地址在上下文的整个生命里不变，所以内部字段指向的地址总是有效的。

标签 `TAG_RES` 表示一个包装对象，`Slot` 里是它的值字。外部指针走 `TAG_PTR`，含义不变。

| 入口 | 作用 |
|---|---|
| `own_new(env, type_id, data, bytes, out)` | 接管 `data`，建包装对象，把 `bytes` 记成 V8 的外部内存；`OK` 之后由宿主的 `drop` 释放，其余状态由插件自己释放。`bytes` 超过 `WEB0_PL_MAX_EXTERNAL_BYTES`（1 TeiB）是 `ERR_ARG` |
| `own_take(env, value, type_id, out)` | 把值收回给插件，外部内存记账归还，包装对象关闭；再取一次是 `ERR_CLOSED` |
| `borrow(env, value, type_id, exclusive, out)` | 借出值直到本次调用结束；`exclusive` 为 1 是独占借用，与本次调用已取的借用冲突时是 `ERR_BORROW`。入口返回时宿主无条件归还本次调用的全部借用，抛异常的调用也一样 |
| `attach` / `attached` | 在对象的 V8 私有槽（`v8::Private`，JS 枚举不到也读不到）写、读一个值。句柄把回调存在这里，“句柄 → 回调 → 句柄”的环整个留在 V8 堆里 |
| `keep` / `kept` / `drop_keep` | 强句柄：跨调用留住一个值。句柄是槽号加代际号，被丢弃或代际已旧的句柄是 `ERR_CLOSED`，不会读到另一个值 |
| `weak_ref` / `weak_get` / `drop_weak` | 弱句柄：只观察、不阻止回收，值被回收后读到 `TAG_NONE` |
| `create_fn(env, desc, out)` | 把插件的闭包做成 JS 函数，`desc->drop` 在 JS 不再引用这个函数或上下文销毁时调用一次 |

`web0_pl_handle_t` 是一台机器字里的句柄：低 20 位是槽，其余是代际，每个槽的代际从进程内一个随机值开始，复用时加一。别的上下文的句柄、复用了槽的旧句柄因此都是 `ERR_CLOSED`，撞上一个已发出的句柄的概率是 2^-44。0 不是句柄。

终结分两遍：第一遍只 `Reset` 弱句柄并登记第二遍，第二遍才调 `drop` 并释放槽。第一遍里不能碰 V8 的其它接口，第二遍里不能执行 JS。上下文销毁时宿主按闭包、资源、句柄的顺序立刻释放，不等回收；包装对象的槽不随上下文销毁而释放，因为同一个 isolate 里的另一个上下文可能还拿着那个对象，它由包装对象自己的第二遍回调释放。

## 缓冲

宿主表的第四组（0305）是字节。构建开了 V8 的沙箱，`ArrayBuffer` 的 backing store 必须落在沙箱地址空间里，所以插件不把自己的堆内存交给 V8：插件要写的那块字节由宿主在沙箱内分配，插件原地填好再提交；插件手上已有的字节，由宿主分配再拷贝一次。

| 标签 | 槽里是什么 |
|---|---|
| `TAG_BUF` | 只读字节：宿主把 `ArrayBuffer` 或视图的 backing store 留到本次调用结束；共享缓冲被拒，别的线程可以改它的字节 |
| `TAG_BUF_MUT` | 可写字节：宿主拒绝共享、已 detach、不可变与用户可 resize 的缓冲；同一 store 与已有的任何借用冲突时被拒，被 pin 钉住的 store 也不能独占借 |

| 入口 | 作用 |
|---|---|
| `buf_alloc(env, len, data, token)` | 在沙箱内分配 `len` 字节并清零（整块会交给 JS，可能先被读），`data` 是写入地址、长度为 0 时是 NULL，`token` 命名这次分配；超出 V8 的上限或分配失败是 `ERR_ARG` |
| `buf_commit(env, token, len, out)` | 把分配包成 `Uint8Array`（`TAG_VALUE`），`len` 必须等于分配长度，`u8.buffer.byteLength` 因此正好是插件填的字节数；`OK` 之后字节归宿主，其余状态仍归插件 |
| `buf_abort(env, token)` | 释放未提交的分配；未知或已提交的 token 是无操作 |
| `buf_new(env, data, len, out)` | 在沙箱内分配并拷贝一次，返回 `Uint8Array`；`OK` 之后字节归宿主 |
| `buf_pin(env, value, data, len, pin)` | 钉住一个 `ArrayBuffer` 或视图的 backing store，返回字节与 pin（`web0_pl_buf_pin_t`，0 不是 pin） |
| `buf_unpin(env, pin)` | 释放一次 pin，未知的 pin 是无操作；上下文关闭时宿主释放剩下的 pin 与未提交的分配 |
| `buf_live(env)` / `buf_live_release` / `buf_live_alive` | 上下文字节的寿命：`buf_live` 取一个引用，跨调用的值持有它；上下文关闭时把标记置死，`buf_live_alive` 因此可以安全地在关闭之后读；值 drop 时归还引用 |

`TAG_BUF` 的槽只在这次调用的入口里有效。借用按 store 记在调用帧里：共享可以多次，独占只能一次，两者互斥；入口返回时（抛异常的调用也一样）全部归还。重入时冲突的借用由宿主的 `BufferTable` 拒绝，但参数封送只返回 bool，所以 JS 看到的是 `TypeError`（消息说明是“被借用”），`ERR_BORROW` 是宿主内部的口径。被 pin 钉住的 store 也不能独占借，反过来 pin 也不能钉住正在被独占借的 store。持有可写借用期间不要经 `obj_get`/`arr_get`/`obj_set`/`arr_set` 访问页面对象：那些调用会跑 getter 与 proxy trap，页面代码可以在那一刻 `transfer()` 或 `resize()`。

ArrayBuffer 的字节由 V8 的 sweeper 自己记账，这里不报 `external_size`；资源（0304）仍按 0304 的账走。

## 异步

宿主表在 0306 追加的一组是 future 与线程池。插件把 `web0_pl_future_t { abi_version, struct_size, data, poll, drop }` 交给宿主，宿主在 JS 线程上建 `Promise` 并当场轮询一次。

- `poll(env, data, waker, ret)` 回答 `OK`（值在 `ret`）、`PENDING`（`ret` 不动）或 `THROW`（异常挂在 `env` 上）。宿主在 `HandleScope` 与 `Context::Scope` 里调它，之后再读 `ret` 的值字；插件自己不开 `HandleScope`。
- `drop(data)` 释放插件那整块分配，恰好一次，在 JS 线程上，不碰 V8、不调宿主；`poll` 从不释放它。就绪、拒绝或上下文销毁时调用。
- `web0_pl_waker_t { ctx, wake }` 的 `ctx` 是进程内的 id，不是指针；`wake` 可以来自任意线程，已结算或上下文已关闭时是空操作。宿主按 id 查表，同一 future 最多投一个轮询任务：任务先清标记再轮询，轮询期间的唤醒最多再投一个。
- 上下文关闭时，宿主先关闭异步表（摘掉 id、`drop` 每个未完成的 future、`Reset` resolver），再走插件的 `context_destroyed` 与句柄、字节表；排队中的任务见到关闭就直接返回。第一版的取消只来自上下文销毁，页面丢弃 Promise 不取消任务。

`spawn_blocking(env, desc)` 是宿主表末尾的入口。`web0_pl_blocking_desc_t { abi_version, struct_size, data, run, drop }` 的 `run(data)` 在 `base::ThreadPool` 的 `MayBlock` 任务里跑，线程上没有 `Env`、没有 V8、没有宿主调用；`run` 之后调 `drop(data)`，任务被关停跳过时由绑定对象的析构调它，宿主拒绝投递（`PostTask` 返回 false）时由宿主在调用线程上 `drop` 一次。被丢弃却既不运行也不析构的任务（`WillPostTask` 泄漏）不会 `drop`：插件那块内存泄漏，但不会二次释放。

## 窗口与 UI 线程

宿主表在 `spawn_blocking` 之后追加了一组窗口入口（1302），这一组把 ABI 升到 `0x00010006`。只追加，旧组的插件照常加载：`host_check` 仍只要求到 `spawn_blocking`，`window_check` 单独判这一组，短表上的窗口调用返回 `ERR_ABI`。

一个 `0x00010005` 的宿主，表在 `spawn_blocking` 处结束：插件调用任何一个窗口入口都得到 `ERR_ABI`（SDK 里是 `HostError::Abi`），`spawn_blocking` 与它之前的入口照常工作。`window_check` 要求表一直长到 `call_cancel`；SDK 在读取每个窗口表项之前先看 `struct_size`，表短就返回 `Abi`，不会读过表的末尾。

调用方身份由宿主填，不由插件给：

- `web0_pl_caller_t { abi_version, struct_size, kind, window_id, context, token_hi, token_lo, origin }`。`kind` 是 `HOST`、`PAGE` 或 `WORKER`；`context` 是进程内的上下文 id；`token_hi/lo` 是 frame token 或 worker token 的两个字；`origin` 只在调用期借用。`window_id` 只是提示，UI 线程按 token 重新解析。
- `caller_get(env, out)` 与 `window_cap(env, out)` 同步返回，是纯数据查询，不往返 UI 线程；后者给平台的窗口能力位 `WEB0_PL_WINCAP_*`。

窗口操作都是异步的：

- 调用带 `web0_pl_call_t { abi_version, struct_size, waker }`，宿主当场返回一个 `web0_pl_call_token_t`。UI 线程做完后写结果并 `wake`，插件下次轮询用 `call_take(env, token, out)` 取走结果。返回 `PENDING` 时槽还在；`ERR_CLOSED` 表示已取消。
- `call_cancel(env, token)` 放弃这次调用；UI 线程仍可能执行操作，结果无处可去。token 从不重用。
- 结果结构 `web0_pl_result_t` 带 `status`、平台错误码、`window_id`/`generation`、窗口能力位、订阅 id 与窗口状态；`message` 只在 `call_take` 调用期可读。
- `waker.ctx == 0` 是 fire-and-forget：UI 线程完成后宿主自己释放槽。

入口：`window_create`（`web0_pl_window_options_t` 带 url、bounds、trust、nav、shape/shape_have 与 cap）、`window_close`、`window_show`、`window_hide`、`window_bounds_get`、`window_bounds_set`、`window_move`、`window_drag`、`window_ignore_mouse`、`window_shape_set`。

`window_on(env, caller, id, kind_mask, cb, data, drop, call, out_subscription, out_token)` 订阅窗口事件，订阅 id 当场返回；事件在上下文的线程上按 `(订阅, 种类)` 合并，最多一个在途任务。`window_off` 停止订阅并在上下文线程上释放 `data`，恰好一次；窗口关闭先发 `closed` 再清掉订阅。事件种类有 moved、resized、focused、blurred、closed、shown、hidden。

`ui_post(env, caller, task, call, out_token)` 把 `web0_pl_ui_task_t { data, run, drop }` 投到 UI 线程：`run` 不碰 V8、不调宿主，返回的状态进结果；运行超过 16 毫秒记一条日志；`drop` 在 UI 线程（跑过）或 JS 线程（没跑）恰好一次。

## 回调、通道与方法

宿主表在 `call_cancel` 之后追加了一组（0308），ABI 版本是 `0x00010007`：`value_call`、`channel_new`、`channel_call`、`channel_emit`、`channel_drop` 与 `add_method`。只追加，`host_check` 仍只要求到 `spawn_blocking`；`callback_check` 单独判这一组，短表上的调用返回 `ERR_ABI`，SDK 先看 `struct_size` 再读表项。

新标签 `WEB0_PL_TAG_FN = 14` 是页面交给插件的函数：槽里是值字，`SlotFromValue` 校验 `IsFunction()`，不是函数抛 `TypeError`。

`value_call(env, fn, recv, arg_li, argc, ret_tag, ret, thrown_message)` 在 JS 线程上同步调一个函数：

- `fn`、`recv` 与参数都是槽，`recv` 为空槽是 `undefined`；参数按 `ValueFromSlot` 还原，`TAG_BUF` 会拷贝成值，`TAG_RES`、`TAG_BUF_MUT` 与 `TAG_FUTURE` 不接受，返回 `ERR_ARG`。
- 返回值按 `ret_tag` 由宿主封送，`undefined` 与 `null` 是空槽；值不对时按 `ret_tag` 抛 `TypeError`，返回 `THROW`。
- 异常留在 `env` 上并返回 `THROW`；`thrown_message` 不为空时填一段借用文本，只在本次调用内有效。调用返回后宿主重查 `is_closed()` 与 `isolate->IsCurrent()`，页面在回调里导航掉上下文时不碰旧状态。

通道把一个函数留在上下文里，跨线程投递工作：

- `channel_new(env, fn, &id)` 拿走函数，返回进程内唯一的 id。
- `channel_call(id, desc, waker)` 与 `channel_emit(id, desc)` 可从任意线程调。`desc` 是 `web0_pl_channel_desc_t { abi_version, struct_size, data, run, drop }`：成功即由宿主接管 `data`，`run(env, fn, data)` 在上下文的序列上跑，跑完 `drop(data)` 一次；`channel_call` 在跑完后唤醒 `waker`，`channel_emit` 不唤醒。
- `desc` 的状态是排队、运行、完成或取消：关闭通道或关闭上下文时，尚未运行的 `desc` 在上下文线程上各 drop 一次，运行中的不取消；取消与运行以原子状态互斥，不会 drop 两次。宿主投递失败时把 `desc` 还给插件并回 `ERR_STATE`；若关闭已在投递中取走它，宿主已 drop 一次并回 `OK`。
- 上下文关闭后 `ERR_CLOSED`；没有序列的上下文（主脚本）返回 `ERR_STATE`，`desc` 留在插件手里，由插件自己释放。
- `channel_drop(id)` 可来自任意线程：摘掉 id，取消尚未运行的调用（各 drop 一次）；函数留到上下文关闭时在上下文的序列上释放，`Global` 只在那时重置。

`add_method(host, type_id, desc)` 登记资源类型的方法。描述符复用函数的那张表，arg 0 是接收者（`TAG_RES`），`argc` 是 1 加声明的参数数，最多 `WEB0_PL_MAX_ARGS`；宿主按类型建 `FunctionTemplate`，方法挂 `PrototypeTemplate()`，实例只有一个内部字段，与 0304 的包装对象相同。原型上的 `constructor` 置为 `undefined`，页面不能 `new`；类型模板本身可构造，只有宿主用它建实例。方法名在同类型内唯一，`constructor`/`__proto__`/`prototype` 被拒，类型必须是本插件登记过的资源。

上下文销毁的顺序是先关通道（未运行的 `desc` 各 drop 一次）、再关异步表、再释放句柄与字节。

## 内存归属

谁分配谁释放。宿主用 PartitionAlloc，插件用它自己的分配器，两边互不释放：

- 插件交给 JS 的字节由宿主在沙箱内分配，V8 在自己的账上释放；插件的 `Vec<u8>`、`Box<[u8]>` 走 `buf_new` 时宿主拷贝一次，插件的那份仍归插件。
- 宿主交给插件的 `TAG_BUF` 字节只在这一次调用内有效，要留就用 `buf_pin` 钉住 backing store；钉住的值在上下文关闭之后读到 `buf_live_alive` 为 0，不再给字节。
- 插件交给宿主保管的 future、闭包与不透明资源，由宿主在 JS 线程上用插件给的释放函数归还：V8 回收包装对象时、`own_take` 收回时，或上下文销毁时，恰好一次。
- 释放函数在上下文的线程上跑，里面不能再调宿主：上下文正在销毁时，宿主表已经不能再用了。
- `external_size` 报出的字节记在 V8 的外部内存账上，值被释放时恰好归还一次，V8 因此更早触发回收。

插件是进程内完全信任的原生代码，两边没有沙箱，插件崩溃就是客户端崩溃。

## 测试

`tests/layout.rs` 从三个方向核对这份声明与头文件一致：

- bindgen 用源码树的 libclang 读头文件，编出一个探针程序，逐类型比对大小、对齐与字段偏移，常量的值也逐一比对。
- 头文件单独以 C99 和 C++ 编译，宏的求值结果与 Rust 侧的计算一致。
- 一个用 C99 写的插件编成动态库，在这里写的宿主上跑通握手、登记与调用，以及主版本不同、结构过短时的拒绝分支。

没同步源码树的机器跳过第一项，没有 C 编译器时跳过后两项。

