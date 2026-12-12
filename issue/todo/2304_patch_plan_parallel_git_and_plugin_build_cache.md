# 2304 patchPlan 并行 Git 调度与 pluginBuild 元数据缓存去二次重编

目标包: `patch`, `script`
目标文件: `patch/lib/patchPlan.js`, `patch/lib/ruleApply.js`, `script/lib/pluginBuild.js`, `script/lib/pluginWatch.js`
前置依赖: 无

## 一、闭环目标

消除构建/补丁工具链的串行子进程、重复哈希与二次完整 `cargo build`：

1. `patch/lib/patchPlan.js` 的 `dirtyLi` 按 `dir_map` 串行 `await cmdRun(['git','diff',...])`；`patchRevert` 对 `file_li` 逐文件 `git checkout -- <basename>`；`patchPlan` 在 `ruleState` 已算 `fp = sha(text)` 后又对同一文本 `sha(entry.text)`，再对结果 `sha(text)`。
2. `script/lib/pluginBuild.js` 的 `buildOnce` 在 Cargo 命中缓存、`WEB0_META_OUT` 为空时，用 `sourceTouch` 递归 `utimes` 改 `src/**/*.rs` 时间戳并强制第二次完整 `cargo build`；`pluginWatch.js` 为抵消副作用维护 `PLAN_TOUCHED`/`mtimeOf` 过滤。

## 二、核心设计与规范要求

1. **`patchPlan.js` 目录级并发与单次哈希**
   - `dirtyLi` 用 `Promise.all([...dir_map].map(([dir, name_li]) => cmdRun([...], resolve(root_dir, dir))))`，各目录一次 `git diff --name-only --relative HEAD -- <names>`。
   - `patchRevert` 先按 `dirname(file)` 聚合待还原文件（跳过 `isAdded`），每目录一次 `git checkout -- <basenames>`；`rm` 的 added 文件仍逐个删。任目录失败聚合成 `ERR_IO` 返回。
   - `ruleState` 返回已计算的 `before_sha: fp`，`patchPlan` 的 `record_map` 直接用它，删除重复 `sha(entry.text)`；`after` 只算一次 `sha(text)`。
2. **`pluginBuild.js` 持久化元数据缓存**
   - 过程宏输出写到 `target/web0-meta/<crate>.txt`（或 crate 的 `CARGO_TARGET_DIR` 下同名路径），旁边存 `src/**/*.rs` + `Cargo.toml` 的指纹（mtime 组合或 sha）。
   - `buildOnce` 先算指纹：命中缓存且 `cargo build` 没有重写 `WEB0_META_OUT` 时，直接复用持久化 `meta.txt` 生成 JSDoc；指纹变了才删除缓存并触发重编。彻底删除 `sourceTouch()` 与第二次 `cargo build`。
   - 删除 `script/lib/pluginBuild.js` 的 `PLAN_TOUCHED` 字段与 `script/lib/pluginWatch.js` 的 `PLAN_TOUCHED`/`mtimeOf` 过滤，watcher 只看源码与 `Cargo.toml` 的真实 mtime。

## 三、测试

- `patch/patch.test.js`：多目录 `dirtyLi`、`patchRevert` 每目录一次 `git checkout`、多规则同文件 `patchPlan` 幂等、`record_map.before` 与 `ruleState` 的 `fp` 一致。
- `script/pluginBuild.test.js`：首次构建生成元数据缓存；二次无改动只调 1 次 `cargo build` 且 `src/*.rs` 时间戳不变；源码改动后元数据刷新。

## 四、相对参考路径

- `patch/lib/patchPlan.js`
- `patch/lib/ruleApply.js`
- `script/lib/pluginBuild.js`
- `script/lib/pluginWatch.js`
- `lib/cmd.js`

## 五、验收标准与执行命令

- `patch/lib/patchPlan.js` 的 `dirtyLi` 与 `patchRevert` 都是目录级 `Promise.all`；`patchPlan` 不再重复 `sha(entry.text)`。
- `script/lib/pluginBuild.js` 无 `sourceTouch`，无改动增量构建只 1 次 `cargo build`；`pluginWatch.js` 无 `PLAN_TOUCHED`/`mtimeOf`。
- 执行 `bun test patch/patch.test.js script/pluginBuild.test.js`、`bun test` 与 `./test.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`bun test patch/patch.test.js script/pluginBuild.test.js` 可验）。

- 前提核对：`patchPlan.js` 的 `dirtyLi` 仍是 `for (const [dir, name_li] of dir_map) { await cmdRun([...]) }`；`patchRevert` 仍是 `for (const file of file_li) { ... await cmdRun(['git','checkout','--',basename(file)], ...) }`；`patchPlan` 在 `ruleState(entry.text, ...)` 之后仍 `before: sha(entry.text)`/`after: sha(text)`，而 `ruleApply.js` 的 `ruleState` 已算 `const fp = sha(text)` 且不返回。`pluginBuild.js` 仍有 `sourceTouch`、`PLAN_TOUCHED`，`pluginWatch.js` 仍有 `PLAN_TOUCHED`/`mtimeOf`。
- 已修：行号（`patchPlan.js:51-71/211-237/127-141`、`pluginBuild.js:230-265`）改为 `dirtyLi`/`patchRevert`/`patchPlan`/`ruleState`/`sourceTouch`/`PLAN_TOUCHED` 符号；目标文件补 `patch/lib/ruleApply.js` 与 `lib/cmd.js`；元数据缓存路径写死为 `target/web0-meta/<crate>.txt`，不留“或其它目录”的模糊表述。
- 依赖：无未归档依赖；纯 JS/工具链，可在任意阶段做。
- 结论：保留，A 类。
