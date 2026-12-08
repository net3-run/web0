[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# blink-plugin-sys

blink_webview 插件 C ABI 的 Rust 声明，与 `embed/include/blink_plugin.h` 逐字段对应。

只放 `#[repr(C)]` 的类型、两张带版本号的函数表与状态码，不做安全包装。插件作者一般直接用上层的 `blink-plugin`。

