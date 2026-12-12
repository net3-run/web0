# P18 性能、复杂度与架构深度重构

本工期基于对标竞品（`deno_core`、`napi-rs`）后的全仓代码审查，聚焦 P17 架构收口之后遗留的性能瓶颈、时间/空间复杂度缺陷、ABI 向下兼容脚手架、防御式编程、以及巨型单文件与 crate 边界问题：统一工作区依赖并合并 3 个微型嵌入 Rust crate，将 `policy` 权限检查降为 $O(1)$ 位掩码；彻底删掉所有历史版本 `struct_size`/`WEB0_PL_FIELD_END` 向下兼容分支并将 18 个窗口 C ABI 入口收口为单一 `window_op`；消除 Rust SDK 异步双重 `Box`、`Arc<HostWaker>` 与逐字符串堆分配；补齐 V8 Fast API 能力并打通纯标量零 `GetCurrentContext()` 直通路径；全面扁平化 C++ 插件与客户端热路径容器（消灭平行 `std::map` 与 $O(N)$ 线性扫描）；拆分 3 个 2000+ 行巨型单文件并裁剪 SDK 编译边界。全程不保留向下兼容，严禁防御式回退。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 1801 | [工作区依赖统一、嵌入 Rust crate 合并与 policy/site 复杂度优化](./1801_workspace_and_embed_rust.md) | 1709 |
| 1802 | [清理 C ABI 向下兼容脚手架，18 个窗口入口收口为单一 window_op](./1802_abi_compat_and_window_op.md) | 1702, 1704, 1708 |
| 1803 | [Rust SDK 异步零二次装箱、无分配 Waker 与可复用 Arena Slab](./1803_sdk_zero_alloc_async_arena.md) | 1802 |
| 1804 | [V8 Fast API 能力补齐、纯标量零开销快路径与 derive 宏去重](./1804_v8_fast_api_and_derive_dedup.md) | 1802 |
| 1805 | [C++ 插件运行时热路径容器扁平化与零堆分配分发](./1805_cpp_flat_containers_and_dispatch.md) | 1707, 1802 |
| 1806 | [拆分巨型单文件 plugin_context.cc、plugin_env.cc 与 sdk/plugin/host.rs](./1806_monolith_split_plugin_and_host.md) | 1706, 1707, 1802, 1805 |
| 1807 | [Rust SDK feature 边界裁剪与 tray/sysinfo/tool 复杂度和防御代码清理](./1807_sdk_crate_split_and_app_cleanup.md) | 1801, 1803 |
| 1808 | [客户端 runtime.cc 与 window_mgr.cc 平行红黑树收敛及职责拆分](./1808_client_runtime_and_window_mgr.md) | 1705, 1706, 1707, 1805 |
