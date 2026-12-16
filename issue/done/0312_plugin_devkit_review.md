# 0312 插件开发台审查修订

目标包: 根工作区, script, web0_plugin_derive
目标文件: ./script/pluginBuild.js, ./script/pluginNew.js, ./script/lib/pluginMeta.js, ./script/lib/pluginDoc.js, ./script/pluginBuild.test.js, ./script/pluginNew.test.js, ./lib/host.js, ./script/lib/gnArg.js, ./crate/sdk/plugin_derive/src/meta.rs, ./crate/sdk/plugin_derive/src/plugin.rs, ./crate/sdk/plugin_derive/src/export.rs
前置依赖: 0309, 0311

## 一、闭环目标

开发会话与审查会话对 0309（插件开发台）的意见在本卡收口：--watch 的三处竞态与死循环修掉，元数据的 name-only 记录补上 js_name 与文档，类型扫描器能处理返回箭头；随后把脚本侧的重复逻辑（扫描器三份、名字正则两份、triple 映射三份）、规范细节与可执行位口径一次清掉，并补齐审查列出的未覆盖测试。与 0311 共享 `plugin.rs` 与 `export.rs` 两个文件，先后由依赖表达（0311 在前）：0311 合拢后 `fast_sig` 的拒绝集与内层属性、fn_li 并存、模块外 impl 三条的改法已定，本卡的 fn_li 元数据条目（第 2 条）落在同一文件，落地时以 0311 已落的展开形态为准，不要回退它的改动。

## 二、核心设计与规范要求

除注明外，位置按符号给出，落地时按符号找。

正确性：

1. --watch 下 SIGINT/SIGTERM 与进行中的构建竞态：`script/pluginBuild.js` 的 `watchRun`。`build` 闭包在 `clientStop(proc)` 之后 `proc = clientStart(...)`，没有 `stopped` 检查；`cleanup` 只 `stop()`、关 watcher、对旧 `proc` 调 `clientStop`。SIGINT 在构建在途时到达：cleanup 收尾后 build 完成、拉起新客户端，随后的 `process.exit(0)` 不杀子进程，留下孤儿客户端。改法：build 闭包在 clientStart 前检查 stopped；cleanup 末尾再补一次 clientStop。
2. fn_li 的 name-only 元数据丢 js_name 与文档：`plugin_derive/src/plugin.rs` 的 fn_li 分支只发 `meta::fn_name_record(&name, &sig::js_ident(&last.ident))`，`meta.rs` 的 `fn_name_record(plugin, name)` 两参不收 js_name 与 docs；full 记录（export.rs 的 `meta::fn_record`）用 JS 名。目标 fn 带 `#[export(js_name = "other")]` 时，full 记录用 JS 名、name-only 记录用 Rust 名，脚本的 `mergeNameOnly` 永远合不上，JSDoc 多出假的导出。改法（按 0309 卡面）：plugin.rs 在 fn_li 循环里查同名 fn 的 js_name 与 docs 传给 fn_name_record，meta.rs 签名补参；不采用「脚本侧丢掉配不上的 name-only 记录」的省事方案。
3. --watch 下元数据恒空的插件死循环：`pluginBuild.js` 的 `buildOnce` 每轮对 src/*.rs `utimes(path, now, now)` 触摸，fs.watch 事件再触发构建。改法：触摸前记录 mtime，只 touch 早于本轮构建开始的文件；或触摸后本轮不再触发。
4. artifactFallback 的三个问题：`pluginBuild.js` 的 `artifactFallback`。`cargo metadata --no-deps --format-version 1` 不带 `--manifest-path`，在工作区成员目录下执行会列出全部成员，`flatMap` 加 `find` 可能选中另一个 crate 的 cdylib；包名里的 `-` 不归一成 `_`，带连字符的包名回退路径找不到产物；产物命名内联写（`lib + '.dll'` 等）不复用 `artName`。改法：argv 加 `--manifest-path`；命名复用 artName；测试桩保持「真 cargo 不认 --target，在 target/<triple>/<profile> 与 target/<profile> 两个候选里找」的兼容（主控条目 D19）。
5. cargo 不存在（ENOENT）时 spawn 异常穿透：`lib/cmd.js` 的 `cmdRun` 直接 `Bun.spawn`，cargo 缺失时异常穿透——非 watch 退出码 1 而非 ERR_CARGO=3，watch 模式未处理 rejection 直接崩掉监听。改法：pluginBuild 侧（或 cmdRun，二选一并写明）catch spawn 异常归一为 `[ERR_CARGO, message]`。
6. 类型扫描器把任何 `>` 都当闭合：`script/lib/pluginMeta.js` 的 `textSplit` 与 `splitAt`、`pluginDoc.js` 的 `tySplit` 同理——深度大于 0 时 `fn() -> u8` 的箭头也算，`Result<fn() -> u8, E>` 被拆成两个参数。改法：深度扫描跳过 `->` 的 `>`；三份扫描器合成一份。
7. JSDoc 映射缺口：`pluginDoc.js` 的 `methodTypeText` 不处理收尾 `Rest<T>`（渲染成普通参数）；`tyJs` 的 `HANDLE_LI` 只有 Own/Take/Ref/RefMut/Js/WeakJs，未映射 JsChannel 与 JsFn。
8. pluginNew.js 的名字校验缺口：导出的 `pluginMake` 不校验名字与保留名（校验只在 `import.meta.main` 里）；`RESERVED_LI` 只有 window、app，没有 tray；dir 为已存在文件时 `readdir` 抛 ENOTDIR，`catch` 归 `errExit(ERR_IO=6)` 而非参数错误 ERR_ARGS=1。补齐校验、tray 入保留名、错误码归 1。
9. 行尾 CRLF 时 flags 字段带 `\r`：`pluginMeta.js` 的 `metaParse` 按 `\n` 切行不裁 `\r`，行尾 CRLF 时 `flagParse` 收到 `'async\r'`，不等于 FLAG_ASYNC。写端是本仓库工具（meta.rs 的 `emit`），CRLF 只来自手工编辑；解析端按行裁掉回车。

可延后（清理与规范，先修正确性）：

10. 文本读写规范：pluginBuild.js 顶部 node:fs/promises 的 `readFile`/`writeFile` 换 `@1-/read` 与 `@3-/write`（readdir 保留）。
11. 下标常量：`buildOnce` 返回 `[0, [name, module, art_path, doc_path]]`、`buildLoop` 返回 `[trigger, stop]`（watchRun 解构），按 PLAN_* 同样式导出常量。
12. `pluginDirOf` 用 `base.endsWith(join('plugin', module))` 判定，`--out /x/my-plugin/demo` 以 'plugin/demo' 结尾被误判。改路径段解析。
13. `--client` 无 `--watch` 时静默忽略（OPT_CLIENT 进了 plan，非 watch 路径不读）：改成报参数错误。
14. 命名与风格：pluginMeta.js 的 `attach` 改动宾命名；pluginMeta.js、pluginDoc.js、pluginNew.js 的连续 `export const`/`const` 合并；pluginNew.js 的 `'0.1.0'` 兜底删掉（未核实，落地前先确认 `versionRead` 的行为）；`--target ''` 静默回退宿主 triple 改报错（已核实：`optOf` 返回空串，TRIPLE_RE 的检查被跳过，`targetOs('')` 落到 `hostOs`）。
15. 结构下沉与去重：pluginBuild.js 与 pluginNew.js 的逻辑下沉到 script/lib/（同目录其它入口都是薄入口）；NAME_RE 两份（pluginBuild.js、pluginNew.js）合一；triple 到 os 的映射三份（lib/host.js、script/lib/gnArg.js、pluginBuild.js）统一到 lib/host.js；PLAN_META 的临时文件构建前删、用后不删，补用后删除。
16. 可执行位口径：script/pluginNew.js 与 script/pluginBuild.js 首行有 `#!/usr/bin/env -S bun` 却是 100644；skill/js.md 要求命令行工具可执行。统一 100755，并把「哪些脚本是命令行入口」的口径写进 js.md 或本卡实现记录。
17. 死代码（全仓复核后收窄）：pluginMeta.js 的 MT_PLUGIN、CO_PLUGIN、ST_PLUGIN、FI_PLUGIN、FLAG_FAST 零引用，删；RE_PLUGIN（`metaMerge` 的 full 集比对）与 FN_PLUGIN（`mergeNameOnly`）在用，保留；KIND_MAP 只在本文件 `recordParse` 用，收窄为模块内常量不再导出。

## 三、测试

- 退出码第 6 档（ERR_IO）补断言；ERR_META 的无名/多插件分支补用例。
- --client 重启与 SIGINT/SIGTERM 收尾：导出 clientStart/clientStop 以便注入，补「构建成功后重启、收尾杀子进程、stop 后不再拉起」（第 1 条的回归）三个用例。
- watchRun 硬编码 node:fs.watch：抽 watcher 层使其可注入，补「触摸不再自触发」与元数据恒空死循环的回归用例。
- artifactFallback：--release 成功路径、Windows `web0_<name>.dll` 命名与连字符包名的 `_` 归一补用例；测试桩保持不带 --target 的兼容。
- derive 单测补「fn_li 的 js_name 与文档」行格式；tyJs 用例补 `&'a str` 带名生命周期；textSplit/splitAt 补 `fn() -> u8` 与 `Result<fn() -> u8, E>` 的用例。
- `bun test script/pluginBuild.test.js script/pluginNew.test.js` 全绿。

## 四、相对参考路径

- ./skill/js.md
- ./template/plugin
- ./script/lib/host.js

## 五、验收标准与执行命令

- `bun test script/pluginBuild.test.js script/pluginNew.test.js` 全绿。
- `./test.sh` 全绿。
- 冒烟：用 pluginNew 建一个临时工程，`bun script/pluginBuild.js --manifest-path <临时工程> --no-copy` 产出 JSDoc 与元数据，名字带连字符与保留名各验一次拒绝路径。
- `cargo test -p web0_plugin_derive` 全绿（与 0311 的 derive 用例互不冲突，0311 在前）。

### 甄别记录

- 全部 17 条逐条核实成立，位置按现行代码改写：第 1 条（build 闭包无 stopped 检查、cleanup 只对旧 proc 收尾）；第 2 条（fn_name_record 两参）；第 3 条（utimes 触摸循环）；第 4 条（cargo metadata 无 --manifest-path、find 任意 cdylib、无 `-`→`_`、命名内联）；第 5 条（cmdRun 的 Bun.spawn 不 catch）；第 6 条（三份扫描器）；第 7 条（HANDLE_LI 无 JsChannel/JsFn、methodTypeText 不处理 Rest）；第 8 条（pluginMake 无校验、RESERVED_LI 无 tray、ENOTDIR 归 ERR_IO=6）；第 9 条（metaParse 不裁 `\r`）。
- 改判：原第 9 条从「推测，落地核实」改判为已核实（解析端确不裁回车）；原第 14 条的 `--target ''` 从「推测」改判为已核实（空串跳过 TRIPLE_RE、落到 hostOs）；原第 17 条死代码清单收窄——FN_PLUGIN 与 RE_PLUGIN 在用（mergeNameOnly 与 full 集比对），只删五个真死的，KIND_MAP 改为收窄可见性而非「不必导出」。
- 删除：无整条删除。
- 未核实：第 14 条里 `'0.1.0'` 兜底一条（来自审查子代理，未读 `versionRead`），落地前先确认。
- 与 0311 的交接：plugin.rs 与 export.rs 由 0311 先改（内层属性、fn_li 并存、模块外 impl、fast_sig 拒绝集）；本卡落地第 2 条时不要回退 0311 的展开形态，fn_name_record 补参以 0311 落定后的 fn_li 分支为起点。
