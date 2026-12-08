# 0309 插件开发台：构建、JSDoc 存根、热重建与测试

目标包: 根工作区, web0_plugin, script
目标文件: ./crate/dev/plugin_example/Cargo.toml, ./crate/dev/plugin_example/src/lib.rs, ./template/plugin/Cargo.toml, ./template/plugin/src/lib.rs, ./script/pluginNew.js, ./script/pluginBuild.js, ./crate/sdk/plugin/src/fake.rs
前置依赖: 0302, 0303, 0304, 0305, 0306, 0308

## 一、闭环目标

新用户从零写出第一个插件并在客户端里用纯 JS ESM 调通，全程一条命令建工程、一条命令跨平台编译并产出纯 JS JSDoc 存根与按规范归位动态库；开发期支持 `--watch` 监听 Rust 源码自动重编并重启客户端；SDK 的回归测试不依赖 Chromium 就能跑。

## 二、核心设计与规范要求

1. 脚手架 `bun script/pluginNew.js <name>` 从 `template/plugin/` 复制出工程：`cdylib` 内含一个同步函数、一个异步函数、一个零拷贝缓冲函数、一个不透明句柄资源示例，以及演示 `client.json` 配置（纯 JS `<script type="module">` 用 `import { ... } from 'web0:<name>'` 调用）。
2. 一键跨平台构建与 JSDoc 生成 `bun script/pluginBuild.js [--target <triple>] [--watch]`：
   - 自动设定 `WEB0_META_OUT` 环境变量运行 `cargo build`，收集过程宏在编译期吐出的函数/常量/资源签名与 `///` 文档注释元数据（无需运行目标二进制，交叉编译 Android/iOS/Windows 同样有效）；
   - 按 0302 的目录与命名规范，将产物拷贝到目标插件目录 `<输出目录>/plugin/<名字>/libweb0_<名字>.<后缀>`（Windows 无 `lib` 前缀）；
   - 由元数据自动生成纯 JS 补全存根 `web0.<名字>.js`（使用标准 `@param` / `@returns` / `@typedef` JSDoc 注释，不用 `.d.ts` 与 TS），供页面开发在编辑器获得完整补全与跳转；
   - `--watch` 模式监听插件 `src/` 与 `Cargo.toml` 改动，防抖触发增量 `cargo build`、更新产物与 JSDoc 存根，并自动重启或拉起客户端验证窗口。
3. `crate/dev/plugin_example` 是仓库自带的示例插件（文件读写、摘要、延迟应答、不透明句柄），同时是宿主测试目标用的测试插件。示例代码与 `web0_plugin` 的 README 保持一致。
4. 分三层测试：
   - 假宿主 `web0_plugin::fake`：纯 Rust 实现函数表，值与不透明槽用内存结构模拟。`cargo test` 不依赖 Chromium，覆盖宏展开、元组/结构体转换、错误、不透明借用检查与异步状态机。
   - 宿主测试目标：真实 V8 加真实插件库（0302）。
   - 客户端端到端：客户端以测试模式加载测试页，ESM 导入插件并把结果打印到标准输出，脚本比对。
5. 插件的构建目标写进模板与文档：macOS、Linux、Windows 各两个，Android 两个，iOS 真机与模拟器各一个。Android 上 15 起要求 16 KB 页对齐。
6. 插件不链接 Chromium 的任何库，也不需要它的头文件。`cargo build` 只需 Rust 工具链与各平台的链接器。iOS 上产物是 cdylib，打包时包成 framework（1103）。
7. 版本对应关系写进 README：ABI 主版本与 `web0_plugin` 版本的对照表。宿主拒绝加载主版本不同的插件，并打印两边的版本号。
8. 对标 Tauri 的插件组成（`examples/api/src-tauri/tauri-plugin-sample/`）：一个插件是五件东西，Rust crate、给页面用的 JS 绑定、权限清单、Android 与 iOS 的原生工程片段、构建脚本生成的权限与类型。web0 的插件保留前两件；权限用清单 `web0.nt` 的 `origin_li`（允许导入插件的来源）替代；原生工程片段由 1405 的移动端工程生成承担；第五件就是本卡的 JSDoc 存根。Tauri 的 `build.rs` 从命令表生成权限与文档，两边不会走样，本卡的 JSDoc 存根同样从 Rust 的导出函数表生成。
9. `script/pluginNew.js` 与 `script/pluginBuild.js` 严格遵守 `./skill/js.md`；其中面向最终应用开发者的插件脚手架、跨平台构建、JSDoc 存根生成与 `--watch` 热重建将在 P14（1407）统一收口到 Rust `web0 plugin` CLI（0309 先打通模板、元数据协议与三层测试基座，不要求最终用户安装 Bun）。

## 三、测试

- 按模板新建的工程通过 `bun script/pluginBuild.js` 构建并产出动态库与 `web0.demo.js` JSDoc 存根，宿主测试目标加载调通全部示例函数。
- 验证 `--watch` 在测试夹具目录下修改源文件后能触发重编回调。
- `./test.sh` 包含假宿主测试，在没拉 Chromium 源码的机器上也能跑通。

## 四、相对参考路径

- https://github.com/tauri-apps/tauri/blob/dev/examples/api/src-tauri/tauri-plugin-sample/
- `./template/plugin/Cargo.toml`
- `./script/pluginNew.js`
- `./script/pluginBuild.js`

## 五、验收标准与执行命令

- `bun script/pluginNew.js demo && cd demo && bun ../script/pluginBuild.js` 一次通过；`./test.sh` 全绿。
