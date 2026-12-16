# 0309 插件开发台：构建、JSDoc 存根与热重建

目标包: 根工作区, web0_plugin, web0_plugin_derive, script
目标文件: ./crate/dev/plugin_example/Cargo.toml, ./crate/dev/plugin_example/src/lib.rs, ./template/plugin/Cargo.toml, ./template/plugin/src/lib.rs, ./template/plugin/main.js, ./template/plugin/ui/index.html, ./template/plugin/ui/main.js, ./script/pluginNew.js, ./script/pluginBuild.js, ./script/lib/pluginMeta.js, ./script/lib/pluginDoc.js, ./script/pluginBuild.test.js, ./script/pluginNew.test.js, ./crate/sdk/plugin_derive/src/meta.rs, ./crate/sdk/plugin_derive/src/resource.rs, ./crate/sdk/plugin_derive/src/field.rs, ./crate/sdk/plugin_derive/src/sig.rs, ./crate/sdk/plugin_derive/src/plugin.rs, ./crate/sdk/plugin/i18n/zh/README.md, ./README.mdt, ./i18n/zh/README.md
前置依赖: 0302, 0303, 0304, 0305, 0306, 0308

## 一、闭环目标

新用户从零写出第一个插件并在客户端里用纯 JS ESM 调通：一条命令建工程，一条命令跨平台编译、把动态库按规范归位、生成纯 JS JSDoc 存根；开发期 `--watch` 监听源码自动重编并重启客户端。SDK 的回归测试不依赖 Chromium。真实 V8 的宿主测试台单开 0310。

## 二、核心设计与规范要求

1. 元数据协议（编译期，`WEB0_META_OUT`）：一行一条，TAB 分隔，字段内 TAB/CR/LF 换空格。在现有 `fn`/`method`/`const` 之外补：
   - `fn`/`method` 末尾加 `flags`（`async`、`fast` 用逗号连接）；`async fn` 的返回类型在 JSDoc 里写成 `Promise<T>`。
   - `resource<TAB>plugin<TAB>Type<TAB>type_name<TAB>docs`；`#[derive(FromJs/ToJs)]` 的 `struct` 与 `field` 记录（字段名、`js_name`、类型、文档），供 `@typedef`。
   - `const` 路径去空格；`fn_li` 形式补 `#[export(js_name)]` 的名字与 `///` 文档。
   - 解析器对未知记录种类向前兼容；同一 `(plugin,kind,type,name)` 的 name-only 记录与完整记录合并，重复去掉。
2. `bun script/pluginBuild.js`：
   - 参数：`--target <triple>`、`--release`、`--watch`、`--manifest-path <dir>`、`--out <dir>`、`--js-doc <path>`、`--module <name>`（覆盖 `#[plugin]` 的模块名，用于 `window` 这类保留名）、`--no-copy`（只生成 JSDoc/元数据）、`--client <cmd>`、`--dry-run`。
   - 构建：`cargo build --manifest-path … --target … [--release] --message-format=json`；`WEB0_META_OUT` 用绝对路径，构建前删除，必要时 `touch` 源码或 `cargo clean -p` 强制过程宏重跑；从 `compiler-artifact` 的 `target.kind` 含 `cdylib` 取产物，回退到 `cargo metadata` 的 target 目录。
   - 归位：按 0302 的 `PluginHost::PathOf`，macOS/Linux/Android 为 `plugin/<name>/libweb0_<name>.so|.dylib`，Windows 为 `web0_<name>.dll`（无 `lib`），iOS 先按 dylib 输出；目录默认 `<out>/plugin/<name>/`。
   - JSDoc：纯 JS `web0.<name>.js`（不用 `.d.ts`/TS），`@param`/`@returns`/`@typedef`/`@property`，async 用 `Promise<…>`，资源方法进 `@typedef`，常量没有类型/值时写 `@type {number}` 并在文件头注明值未知；类型映射 `bool→boolean`、整数/浮点→`number`（`i64/u64` 写 `number|bigint`）、`String/&str→string`、`Vec<T>→T[]`、`Option<T>→T|undefined`、元组→`[A,B]`、`Buf/MutBuf/OwnedBuf/PinnedBuf→Uint8Array`、`Own/Take/Ref/RefMut/Js→T`、`JsFunction→Function`、`Value→*`、`Rest<T>` 末尾→rest 参数、`()`→`void`；`*/` 转义。
   - `--watch`：监听插件 `src/` 与 `Cargo.toml`，约 150ms 防抖、构建中再来一轮只重建一次；成功后更新产物与 JSDoc，再重启 `--client`（SIGTERM 宽限后 SIGKILL），失败保留旧客户端；忽略 `target/`、`.git`、临时文件；SIGINT/SIGTERM 收尾子进程。
   - 退出码：参数 1、目标 2、cargo 3、元数据 4、产物 5、I/O 6；错误走仓库的 `errExit`。
3. `bun script/pluginNew.js <name>`：从 `template/plugin/` 复制；名字按 `[a-z_][a-z0-9_]*`，拒绝 `window`/`app` 保留名与已存在的非空目录（`--force` 覆盖）；替换 `__NAME__`/`__SDK_PATH__`/`__VERSION__`；模板带 `[workspace]` 空表避免并入仓库工作区，`crate-type=["cdylib","rlib"]`，`main.js` 用 `loadPlugin([…])`，`ui/` 页面 `import … from 'web0:<name>'`。
4. `crate/dev/plugin_example`（包名 `web0_plugin_example`，模块名 `demo`，避开现有 C fixture `example`）：同步加/元组/结构体、`Result` 错误、panic、`async later`、`MutBuf`/`OwnedBuf`、`#[resource] Counter` 与 `#[export] impl Counter` 方法。它同时是 0310 的测试插件。
5. 三层测试的划分：假宿主（现有 `tests/value.rs` 的 fake）覆盖宏与状态机；真实 V8 宿主测试台是 0310；客户端端到端由 1303/1306 的用例承担。本卡只保证 `./test.sh` 不依赖 Chromium。
6. 文档：`web0_plugin` README 的 ABI 主版本与 SDK 版本对照表；删除“value/future 不支持”等过时说法；模板的构建目标列 macOS/Linux/Windows 各两个、Android 两个、iOS 真机与模拟器（实际工具链由 1405/1407 收口）。宿主拒载时打印两边 ABI 版本（`plugin_host.cc` 的小改动）。

## 三、测试

- `script/pluginBuild.test.js`：元数据解析（未知记录、重复合并、字段 TAB）、参数/类型解析（泛型逗号、`::`、生命周期）、类型映射、JSDoc 文本与 async 的 `Promise`、`@typedef` 资源方法、产物命名与目录、argv 构造、退出码；用 PATH 上的假 `cargo` 写假元数据与假产物，验证 `WEB0_META_OUT` 绝对路径、复制与 JSDoc 输出；`--dry-run` 不执行 cargo。
- `script/pluginNew.test.js`：合法名建出模板；非法/保留名失败；非空目录失败；生成的 `Cargo.toml` 含 `[workspace]` 与 `crate-type`；`main.js` 用 `web0:<name>`；`--dry-run` 构建输出预期命令。
- 端到端（不依赖 Chromium）：`bun script/pluginNew.js demo` 在临时目录生成工程，用假 cargo 或本机 cargo 跑 `pluginBuild.js --dry-run`；`./test.sh` 全绿。
- `--watch`：用可注入的 watcher/定时器测试防抖与“构建中再来一轮只重建一次”，不真的等 150ms。
- 元数据扩展：derive 单测断言 `async`/`fast`/`resource`/`struct`/`field` 的行格式；`const_li` 去空格；`fn_li` 的 `js_name` 与文档。
- `./test.sh`、`./sh/clippy.sh` 通过。

## 四、相对参考路径

- https://github.com/tauri-apps/tauri/blob/dev/examples/api/src-tauri/tauri-plugin-sample/
- `./engine/src/v8/include/v8-script.h:371`
- `./embed/plugin/plugin_host.cc:386`（产物命名与目录）
- `./crate/sdk/plugin_derive/src/meta.rs:25`

## 五、验收标准与执行命令

- `bun script/pluginNew.js demo && cd demo && bun ../script/pluginBuild.js --dry-run` 一次通过；用本机 cargo 构建时产出 `libweb0_demo.dylib` 与 `web0.demo.js`。
- `bun test script/pluginBuild.test.js script/pluginNew.test.js` 与 `./test.sh` 全绿；`./sh/clippy.sh` 无告警。
- 未做（明确转卡）：真实 V8 宿主测试台与 `web0_plugin::fake` 的独立 dev crate 归 0310；跨平台工具链、iOS framework、静态 shell 与最终用户 CLI 归 1405/1407；`web0:window` 的登记与能力裁剪归 1303。
