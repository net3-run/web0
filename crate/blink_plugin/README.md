[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# blink-plugin

blink_webview 的插件 SDK。用 Rust 写函数，编译成动态库，页面里的 JS 直接调用。

调用同步直调，也支持异步；二进制零拷贝，Rust 侧的对象交给 V8 的垃圾回收管理。只依赖 `blink-plugin-sys`，不依赖 serde 与 tokio。

