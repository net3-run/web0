# 0303 SDK：值、元组转换、驻留键与同步函数

目标包: web0-plugin, web0-plugin-derive
目标文件: ./crate/web0_plugin/Cargo.toml, ./crate/web0_plugin/src/lib.rs, ./crate/web0_plugin/src/env.rs, ./crate/web0_plugin/src/value.rs, ./crate/web0_plugin/src/convert.rs, ./crate/web0_plugin/src/error.rs, ./crate/web0_plugin_derive/Cargo.toml, ./crate/web0_plugin_derive/src/lib.rs
前置依赖: 0301, 0302

## 一、闭环目标

插件作者写一个普通的 Rust 函数（参数可用标量、结构体、元组、借用缓冲或 0304 不透明资源），加一行 `#[web0_plugin::export]` 并在模块/清单里登记，页面 JS 通过 ESM 按需导入即可调用。转换零多余堆分配，结构体字段键在 V8 侧驻留缓存，编译期同步吐出函数元数据供 0309 生成纯 JS JSDoc 存根。

## 二、核心设计与规范要求

1. `Env<'scope>` 是一次调用的上下文，带生命周期标记。它只能来自回调入口，所以离开调用就拿不到任何借用值。
2. 借用值 `Value<'scope>` 包着 `web0_pl_value_t`。同步函数可以直接收它，用完即弃。
3. 转换有三个 trait：`FromJs`（JS 到 Rust）、`ToJs`（Rust 到 JS）、`JsType`（给出参数标签）。内置实现：
   - 整数与浮点：先判类型再取值，越界报 `RangeError`。
   - `bool`、`String`（拷贝）、`&str`（借用，见 0305 单字节/栈缓冲策略）。
   - `Option<T>`：`undefined` 与 `null` 转成 `None`。
   - 元组 `(A, B)`、`(A, B, C)`、`(A, B, C, D)`：零样板直转定长 JS 数组 `[a, b]`，完美契合 `./skill/js.md` 的多值解构返回规范，无需为了返回 2–3 个值强行定义结构体。
   - `Vec<T>`，以及 `Value` 原样透传。
   - `#[derive(FromJs, ToJs)]` 给结构体生成逐字段转换，字段名即属性名，`#[web0(js_name = "...")]` 可改名。
4. 结构体属性键按 isolate 驻留缓存：宿主表提供 `key_intern(env, utf8_ptr, len) -> uint32_t` 及按键 ID 读写属性的接口。底层在 `PluginIsolateData` 里维护常量串对应的 `v8::Eternal<v8::String>` 表（`./engine/src/v8/include/v8-persistent-handle.h:45`），插件侧用 `OnceLock<u32>` 缓存键 ID，消除每次结构化传参时重复构造 V8 String 的堆分配与编码开销。
5. 标签驱动：标量的参数标签就是它自己的类型，宿主按标签直接封送进参数槽，入口里没有宿主调用。结构体、枚举与透传值的标签是 `value`，由插件侧转换代码经宿主函数（配合驻留键 ID）读写属性。宏按参数类型自动选择。
6. `#[export] fn add(a: u32, b: u32) -> u32` 生成描述符常量（名字、参数标签数组、返回标签、慢入口指针，以及当签名满足条件时自动附带的 0307 Fast API 入口指针）和包装入口函数。入口读参数槽、调原函数、写回返回槽。返回 `Result` 时，`Err` 转成异常后返回状态 `1`。
7. 稳定注册（不用链接器分布式切片）：避免 iOS/macOS/Windows 在 LTO 与 `opt-size` 下静默裁剪未引用切片符号，提供两种显式零魔法注册方式，5 平台 100% 确定：
   - 单模块内联：`#[web0_plugin::plugin(name = "math")] mod api { #[export] pub fn add(...) ... }`；
   - 多模块拆分：`web0_plugin::plugin!("math", [math::add, hash::sha256, consts::MODE_PET])`，同时支持导出数值常量到 ESM 模块。
   两者均生成导出的 `web0_plugin_main` 与描述符表。
8. 编译期元数据吐出：过程宏在读取到环境变量 `WEB0_META_OUT` 时，将导出函数名、参数名、Rust 类型映射、文档注释 `///`、常数与资源名以轻量行记录写入目标文件，供 0309 的 `script/pluginBuild.js` 离线生成纯 JS JSDoc 存根（交叉编译同样有效）。
9. `JsError` 带种类（`Error`、`TypeError`、`RangeError` 或自定义类名）、消息与可选数值错误码/数据，实现 `std::error::Error` 的错误自动转成 `Error`。
10. 入口包 `catch_unwind`，panic 转成 JS 的 `Error`。插件以 `panic = "abort"` 构建时不做转换。
11. 属性：`#[export(js_name = "...")]`、`#[export(fast)]`（0307 强制快速调用编译期断言）、`#[export(skip)]`；末尾 `Rest<Value>` / `Vec<Value>` 收多余参数，中间 `Option<T>` 允许省略。必填参数缺失报 `TypeError`，消息带上函数名与参数名。
12. `web0-plugin` 只依赖 `web0-plugin-sys`，不依赖 serde 与 tokio；严格遵守 `./skill/rust.md`，回调擦除一律用泛型单态化函数指针加 `void*`，禁止 `dyn`。

## 三、测试

- 假宿主（0309）下测宏展开：整数、浮点、字符串、`Option`、元组解构、结构体（含驻留键 ID 校验）、透传值与数值常量导出，参数缺失与类型不符错误消息逐字比对。
- 验证 `WEB0_META_OUT` 在编译期准确吐出签名与注释记录。
- 宿主测试目标里跑真实 V8：两数相加、元组返回、结构体参数、抛异常、panic 被转成异常。

## 四、相对参考路径

- `./engine/src/v8/include/v8-value.h:137`
- `./engine/src/v8/include/v8-value.h:147`
- `./engine/src/v8/include/v8-value.h:470`
- `./engine/src/v8/include/v8-primitive.h:231`
- `./engine/src/v8/include/v8-primitive.h:522`
- `./engine/src/v8/include/v8-persistent-handle.h:45`
- `./engine/src/v8/include/v8-exception.h:34`

## 五、验收标准与执行命令

- `cargo test -p web0-plugin -p web0-plugin-derive` 全绿；宿主测试目标里同步函数的用例全绿。
