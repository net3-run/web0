# 0303 SDK：值、转换、错误与同步函数

目标包: blink-plugin, blink-plugin-derive
目标文件: ./crate/blink_plugin/Cargo.toml, ./crate/blink_plugin/src/lib.rs, ./crate/blink_plugin/src/env.rs, ./crate/blink_plugin/src/value.rs, ./crate/blink_plugin/src/convert.rs, ./crate/blink_plugin/src/error.rs, ./crate/blink_plugin_derive/Cargo.toml, ./crate/blink_plugin_derive/src/lib.rs
前置依赖: 0301, 0302

## 一、闭环目标

插件作者写一个普通的 Rust 函数，加一行 `#[blink_plugin::function]`，页面里就能调用。参数按类型自动转换，返回值自动转回 JS，`Err` 变成 JS 异常。

## 二、核心设计与规范要求

1. `Env<'scope>` 是一次调用的上下文，带生命周期标记。它只能来自回调入口，所以离开调用就拿不到任何借用值。
2. 借用值 `Value<'scope>` 包着 `blink_pl_value_t`。同步函数可以直接收它，用完即弃。
3. 转换有三个 trait：`FromJs`（JS 到 Rust）、`ToJs`（Rust 到 JS）、`JsType`（给出参数标签）。内置实现：
   - 整数与浮点：先判类型再取值，越界报 `RangeError`。
   - `bool`、`String`（拷贝）、`&str`（借用，见 0305 的字符串一条）。
   - `Option<T>`：`undefined` 与 `null` 转成 `None`。
   - `Vec<T>`，以及 `Value` 原样透传。
   - `#[derive(FromJs, ToJs)]` 给结构体生成逐字段的转换，字段名即属性名，`#[blink(js_name)]` 可改。
4. 标签驱动：标量的参数标签就是它自己的类型，宿主按标签直接封送进参数槽，入口里没有宿主调用。结构体、枚举与透传值的标签是 `value`，由插件侧的转换代码经宿主函数读属性。宏按参数类型自动选择。
5. `#[function] fn add(a: u32, b: u32) -> u32` 生成一个描述符常量（名字、参数标签数组、返回标签、入口指针）和一个入口函数。入口读参数槽、调原函数、把结果写回返回槽。返回 `Result` 时，`Err` 转成异常后返回状态 `1`。
6. 汇总注册：`#[blink_plugin::plugin(name = "math")] mod api { ... }` 生成导出的 `blink_plugin_main` 与描述符表。分散在多个模块的函数用分布式切片登记，不靠构造函数的执行顺序。
7. `JsError` 带种类（`Error`、`TypeError`、`RangeError` 或自定义类名）、消息与可选属性，`std::error::Error` 的实现自动转成 `Error`。
8. 入口包 `catch_unwind`，panic 转成 JS 的 `Error`。插件以 `panic = "abort"` 构建时不做转换。
9. 属性：`js_name`、`fast`（0307）、`skip`。末尾的 `Vec<Value>` 收多余参数；中间的 `Option<T>` 允许省略。必填参数缺失报 `TypeError`，消息带上函数名与参数名。
10. `blink-plugin` 只依赖 `blink-plugin-sys`，不依赖 serde 与 tokio。
11. 回调的擦除一律是泛型单态化出的函数指针加 `void*`，按 `./skill/rust.md` 不用 `dyn`。

## 三、测试

- 假宿主（0309）下测宏展开：整数、浮点、字符串、`Option`、结构体、透传值各一例，参数缺失与类型不符的错误消息逐字比对。
- 宿主测试目标里跑真实 V8：两数相加、结构体参数、抛异常、panic 被转成异常。

## 四、相对参考路径

- `./engine/src/v8/include/v8-value.h:137`
- `./engine/src/v8/include/v8-value.h:147`
- `./engine/src/v8/include/v8-value.h:470`
- `./engine/src/v8/include/v8-primitive.h:231`
- `./engine/src/v8/include/v8-primitive.h:522`
- `./engine/src/v8/include/v8-exception.h:34`

## 五、验收标准与执行命令

- `cargo test -p blink-plugin -p blink-plugin-derive` 全绿；宿主测试目标里同步函数的用例全绿。
