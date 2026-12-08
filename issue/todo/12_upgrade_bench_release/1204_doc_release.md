# 1204 多语言文档、clippy 与收尾

目标包: 根工作区, blink-plugin
目标文件: ./README.mdt, ./i18n/zh/README.md, ./crate/blink_plugin/README.mdt, ./crate/blink_plugin/i18n/zh/README.md
前置依赖: 1201, 1202, 1203

## 一、闭环目标

发布前的文档与规范收尾：根 README 与 `blink-plugin` 的 README 按 `./skill/doc.md` 重写并生成多语言版本，全仓 clippy 零警告，校验工具全绿。

## 二、核心设计与规范要求

1. 根 README：产品形态（`blink_client`、`client.json`、插件系统）、构建流程（`bun script/chromiumSync.js --init --sync` → `bun patch.js --apply` → `bun script/build.js --features <列表>`）、特性矩阵入口、基准摘要（指向 1202 的 `./issue/bench_summary.md`）。旧的三层封装与外部运行时对接的描述全部清除。
2. `blink-plugin` 的 README：C ABI 与 Rust SDK 的关系、快速上手（0309 的 `script/pluginNew.js`）、值与错误、异步、快速调用、回调与对象的能力边界、各平台插件产物的目标三元组、ABI 主版本与 `blink-plugin` 版本的对照表（0301）。
3. 中文写在 `i18n/zh/README.md`，`README.mdt` 开头放徽章（未发 crates.io 前不放 crates.io 与 docs.rs 徽章），用 `${ ./片段.md }` 相对引用避免硬编码 `zh`；文档里的示例命令与真实脚本一致。
4. 全仓按 `./skill/doc.md` 过一遍：代码注释、示例、文档三者同步；引用外部依赖用绝对链接。
5. 邀请子代理按 `./skill/rust.md` 与 `./skill/js.md` 审查全仓核心代码并完成优化；`./sh/clippy.sh` 零警告，无 `allow` 绕过。
6. 经用户审阅确认后执行 `i18n-site` 与 `bun x mdt` 生成多语言 `README.md`。

## 三、测试

- 文档链接检查与 `mdt` 生成一致性检查。
- `./sh/clippy.sh` 零警告；`./test.sh` 与 `tool/` 全套校验通过。

## 四、相对参考路径

- `./skill/doc.md:1`
- `./skill/bench.md:1`
- `./skill/rust.md:1`
- `./skill/js.md:1`

## 五、验收标准与执行命令

- `./sh/clippy.sh`、`./test.sh`、`bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`、`bun tool/featureMatrixCheck.js` 全绿；根与 `blink-plugin` 的中英 README 全部生成。
