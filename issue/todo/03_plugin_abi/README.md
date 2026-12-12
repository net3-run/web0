# P03 插件 C ABI 与 Rust SDK

本工期是新方向的核心：用户用 Rust 写插件，编译成动态库，页面里的 JS 通过 ESM 按需导入（`import { ... } from 'web0:<插件>'`）直接调用。0301 定下宿主与插件之间的 C ABI；0302 在客户端里加载插件，按策略表判定来源能不能导入这个模块，通过 `web0:` 协议按需懒实例化上下文；0303 到 0306 依次交付 SDK 的同步函数、不透明 GC 句柄与 `v8::Private` 防循环引用、零拷贝缓冲与异步；0307 给桌面与 Android 默认开启自动 V8 快速调用；0308 补齐回调、可选资源原型方法与跨线程通道；0309 收尾纯 JS 脚手架、跨平台构建、JSDoc 存根生成与源码监听热重建；0310 用真实 V8 isolate 跑通同步/异步/句柄/方法/通道的宿主测试台。同步路径按最省的形态设计，因为无 JIT 的 iOS 只能走它。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 0301 | [插件 C ABI 规范与 sys crate](../../done/03_plugin_abi/0301_plugin_c_abi.md) | 0106 |
| 0302 | [宿主：加载插件、ESM 懒安装与上下文](../../done/03_plugin_abi/0302_plugin_host_load.md) | 0202, 0301, 0206, 1601 |
| 0303 | [SDK：值、元组转换、驻留键与同步函数](../../done/03_plugin_abi/0303_sdk_value_function.md) | 0301, 0302 |
| 0304 | [GC：不透明句柄、私有槽防环与外部内存记账](../../done/03_plugin_abi/0304_sdk_gc_handle.md) | 0303 |
| 0305 | [二进制：同步与异步零拷贝缓冲](../../done/03_plugin_abi/0305_sdk_buffer.md) | 0303, 0304 |
| 0306 | [异步：Promise、JS 线程轮询与跨线程完成](../../done/03_plugin_abi/0306_sdk_async.md) | 0304, 0305 |
| 0307 | [快速调用：自动 V8 Fast API 与强制断言](../../done/03_plugin_abi/0307_sdk_fast_call.md) | 0303, 0306 |
| 0308 | [回调、资源方法与跨线程通道](../../done/03_plugin_abi/0308_sdk_callback_class.md) | 0304, 0306 |
| 0309 | [插件开发台：构建、JSDoc 存根与热重建](../../done/03_plugin_abi/0309_plugin_dev_kit.md) | 0302, 0303, 0304, 0305, 0306, 0308 |
| 0310 | [真实 V8 宿主测试台](../../done/03_plugin_abi/0310_plugin_v8_bench.md) | 0309 |
| 0311 | [SDK、快速调用与插件宿主审查修订](../../done/03_plugin_abi/0311_sdk_fast_call_review.md) | 0307 |
| 0312 | [插件开发台审查修订](../../done/03_plugin_abi/0312_plugin_devkit_review.md) | 0309, 0311 |
