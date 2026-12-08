# 0301 插件 C ABI 规范与 sys crate

目标包: embed, blink-plugin-sys
目标文件: ./embed/include/blink_plugin.h, ./crate/blink_plugin_sys/Cargo.toml, ./crate/blink_plugin_sys/src/lib.rs, ./crate/blink_plugin_sys/tests/layout.rs
前置依赖: 0106

## 一、闭环目标

把宿主与插件之间的边界定成一份纯 C99 头文件，外加一份逐字段对应的 Rust 声明：加载入口、两张带版本号的函数表、参数槽、状态码与内存归属规则。本工期后面的每张卡只往这张表上追加。

## 二、核心设计与规范要求

1. 入口只有一个：`int blink_plugin_main(const blink_pl_host_t* host, blink_pl_plugin_t* out)`。插件动态库只导出这一个符号，宿主加载后按名字取它。
2. 两张函数表的前两个字段都是 `abi_version` 与 `struct_size`。主版本号不同、或表长小于自己需要的，拒绝加载。表只追加字段，不改已有字段的含义。
3. 宿主表 `blink_pl_host_t` 按用途分组，由各卡追加：值与类型判断（0303）、句柄与终结（0304）、缓冲（0305）、异步（0306）、回调（0308）。每个函数的第一个参数都是 `blink_pl_env_t`，即一个 JS 上下文在它自己线程上的句柄。
4. 插件表 `blink_pl_plugin_t` 有三个入口：`register` 每个进程调一次，逐条登记函数描述符；`context_created` 与 `context_destroyed` 可选，随上下文的创建与销毁调。
5. 值不封装。`blink_pl_value_t` 就是 V8 的局部句柄按值传的一个机器字，只在一次调用内、在当前线程上有效。要留住它必须换成 0304 的句柄。同步调用的参数因此不需要任何装箱。
6. 参数槽 `blink_pl_slot_t` 是带标签的联合：布尔、i32、u32、i64、u64、f64、指针、`buf{data, len}`、`str{data, len}`、`value`、`future`。同步函数的统一入口是 `blink_pl_status_t (*)(blink_pl_env_t, const blink_pl_slot_t* args, uint32_t argc, blink_pl_slot_t* ret)`。
7. 参数的类型由函数描述符里的标签数组给出。宿主按标签在 C++ 侧一次封送完（0303），插件入口只剩几条读取指令，同步路径上没有逐参数的宿主调用。这是无 JIT 的 iOS 唯一能走的路径，按最省的形态定（0307）。
8. 状态码：`0` 成功，`1` 抛出。抛出之前插件先调 `blink_pl_throw` 把异常挂在 env 上。不跨边界传 `Result`。
9. 内存归属，谁分配谁释放：
   - 插件交给 JS 的缓冲带自己的释放函数。
   - 宿主交给插件的指针只在调用内有效，要留就自己拷。
   - 插件交给宿主保管的 future、闭包与对象，在 JS 线程上用插件给的 drop 函数归还。
   - 宿主用 PartitionAlloc，插件用 Rust 的分配器，两边不互相释放。
10. 只用基本整数类型与指针，全部 `extern "C"` 与 `#[repr(C)]`，不出现 C++ 类型、STL、`Vec`、`String`。所有回调都经函数表传入，插件不引用宿主导出的任何符号，Windows 上因此不需要导入库。
11. `blink-plugin-sys` 的声明手写，发布物不靠 bindgen 生成。测试里用源码树自带的 clang 跑一次 bindgen，与手写声明逐类型比对大小、对齐与字段偏移。
12. 命名：C 侧前缀 `blink_pl_`，Rust 侧宏入口是 `blink_plugin::plugin` 与 `blink_plugin::function`，JS 侧根命名空间默认是 `blink`（0302）。

## 三、测试

- `cargo test -p blink-plugin-sys`：bindgen 对照全部类型与两张表，大小、对齐、偏移逐项相等；主版本不同、表长不足的拒绝分支各一例。
- 头文件单独用 C 编译器以 C99 编译通过，不依赖任何 C++ 头。

## 四、相对参考路径

- `./engine/src/base/native_library.h:73`
- `./engine/src/v8/include/v8-local-handle.h:361`
- `./engine/src/v8/include/v8-internal.h:38`

## 五、验收标准与执行命令

- `cargo test -p blink-plugin-sys` 全绿，`./test.sh` 通过。
