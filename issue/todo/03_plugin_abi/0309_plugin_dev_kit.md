# 0309 插件开发台：脚手架、示例与测试

目标包: 根工作区, blink-plugin, script
目标文件: ./crate/plugin_example/Cargo.toml, ./crate/plugin_example/src/lib.rs, ./template/plugin/Cargo.toml, ./template/plugin/src/lib.rs, ./script/pluginNew.js, ./crate/blink_plugin/src/fake.rs
前置依赖: 0302, 0303, 0304, 0305, 0306, 0308

## 一、闭环目标

新用户从零写出第一个插件并在客户端里调通，全程一条命令起项目、一条命令构建。SDK 的回归测试不依赖 Chromium 就能跑。

## 二、核心设计与规范要求

1. `bun script/pluginNew.js <name>` 从 `template/plugin/` 复制出工程：`cdylib` 加一个同步函数、一个异步函数、一个缓冲函数，说明里写清怎么接进客户端配置。
2. `crate/plugin_example` 是仓库自带的示例插件（文件读写、摘要、延迟应答），同时是宿主测试目标用的测试插件。示例代码与 `blink-plugin` 的 README 保持一致，文档规范要求 examples 与文档同步。
3. 分三层测试：
   - 假宿主 `blink_plugin::fake`：纯 Rust 实现函数表，值用枚举模拟。`cargo test` 不依赖 Chromium，覆盖宏展开、转换、错误与异步状态机。
   - 宿主测试目标：真实 V8 加真实插件库（0302）。
   - 客户端端到端：客户端以测试模式加载测试页，页面把结果打印到标准输出，脚本比对。
4. 插件的构建目标写进模板与文档：macOS、Linux、Windows 各两个，Android 两个，iOS 真机与模拟器各一个。Android 上 15 起要求 16 KB 页对齐。
5. 插件不链接 Chromium 的任何库，也不需要它的头文件。`cargo build` 只需 Rust 工具链与各平台的链接器。iOS 上产物是 cdylib，打包时包成 framework（1103）。
6. 版本对应关系写进 README：ABI 主版本与 `blink-plugin` 版本的对照表。宿主拒绝加载主版本不同的插件，并打印两边的版本号。
7. `script/pluginNew.js` 遵守 `./skill/js.md`。

## 三、测试

- 按模板新建的工程 `cargo build` 通过，并被宿主测试目标加载调通三个示例函数。
- `./test.sh` 包含假宿主测试，在没拉 Chromium 源码的机器上也能跑通。

## 四、相对参考路径

- `./template/plugin/Cargo.toml`
- `./script/pluginNew.js`

## 五、验收标准与执行命令

- `bun script/pluginNew.js demo && cd demo && cargo build` 一次通过；`./test.sh` 全绿。
