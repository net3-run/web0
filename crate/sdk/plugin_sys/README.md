[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_plugin_sys

web0 插件接口的 Rust 声明，与头文件 `embed/include/web0_plugin.h` 逐字段对应。

宿主与插件之间只隔一层 C。插件是一个动态库，只导出 `web0_plugin_main` 一个符号；要宿主做的事都经宿主函数表调用，自己不链接宿主的任何符号，所以 Windows 上不需要导入库。

这里只有 `#[repr(C)]` 的类型、两张带版本号的函数表与状态码，不做安全包装。写插件用上层的 `web0_plugin`，这一层给宿主和测试用。

- [版本与长度](#版本与长度)
- [调用](#调用)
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

参数与返回值装在槽 `Slot` 里，由标签 `Tag` 说明联合体里是哪一种：布尔、`i32`、`u32`、`i64`、`u64`、`f64`、指针、只读字节、UTF-8 字符串、V8 句柄或 future。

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

## 内存归属

谁分配谁释放。宿主用 PartitionAlloc，插件用它自己的分配器，两边互不释放：

- 插件交给 JS 的缓冲，带插件自己的释放函数。
- 宿主交给插件的指针只在这一次调用内有效，要留就自己拷贝。
- 插件交给宿主保管的 future、闭包与不透明资源，由宿主在 JS 线程上用插件给的释放函数归还。

插件是进程内完全信任的原生代码，两边没有沙箱，插件崩溃就是客户端崩溃。

## 测试

`tests/layout.rs` 从三个方向核对这份声明与头文件一致：

- bindgen 用源码树的 libclang 读头文件，编出一个探针程序，逐类型比对大小、对齐与字段偏移，常量的值也逐一比对。
- 头文件单独以 C99 和 C++ 编译，宏的求值结果与 Rust 侧的计算一致。
- 一个用 C99 写的插件编成动态库，在这里写的宿主上跑通握手、登记与调用，以及主版本不同、结构过短时的拒绝分支。

没同步源码树的机器跳过第一项，没有 C 编译器时跳过后两项。

