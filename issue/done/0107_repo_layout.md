# 0107 仓库目录按层重组：crate 分组、app 目录、补丁规则目录

目标包: 根工作区, crate, patch, script, tool
目标文件: ./Cargo.toml, ./patch/lib/ruleRegistry.js, ./patch/patch.test.js, ./script/lib/gnArg.js, ./issue/index.md, ./todo.md, ./README.mdt, ./i18n/zh/README.md
前置依赖: 0106

## 一、闭环目标

目录按「给谁用」分层，每一类内容只有一个去处：

| 原来 | 现在 | 给谁用 |
|---|---|---|
| `crate/plugin_sys`、`crate/plugin`、`crate/plugin_derive` | `crate/sdk/plugin_sys`、`crate/sdk/plugin`、`crate/sdk/plugin_derive` | 应用与插件开发者，链接进应用 |
| `crate/plugin_window`、`crate/plugin_tray`（待建） | `crate/builtin/window`、`crate/builtin/tray` | 随客户端发布的内置插件 |
| `crate/cfg`、`crate/icon`、`crate/engine`、`crate/pack`、`crate/cli` | `crate/tool/cfg` 等五个 | 应用开发者，脚手架工具链，零 Bun 依赖 |
| `crate/plugin_example`（待建） | `crate/dev/plugin_example`、`crate/dev/cdp` | 开发自动化，不随应用发布 |
| `example/pet`（待建） | `app/pet` | 示例应用 |
| 无 | `app/sysinfo` | 参考应用（1505） |
| `patch/*.js` 规则模块 | `patch/rule/*.js`，引擎仍在 `patch/lib` | 跟进 Chromium 的补丁 |

包名不变，都是 `web0_` 前缀；目录名不带前缀。`embed/`、`engine/`、`script/`、`tool/`、`lib/` 的位置不变。

## 二、核心设计与规范要求

1. 只搬不改：代码搬家自成一个提交，功能改动不混进去；全部用 `git mv`，历史跟着文件走。提交前工作区里已有的未提交改动（0201、1402、1403）由人先提交，这一步在 `todo.md` 里交代。
2. 路径引用全仓一起改，以 `bun tool/issueRefCheck.js` 为准，坏引用为 0：`Cargo.toml` 的 `members` 与各包的 `homepage`、`repository`；`script/lib/gnArg.js` 里 `table.rs` 的输出路径；`crate/tool/cfg/tests/vector.rs` 与 `crate/tool/icon/tests/icon.rs` 里 `include_str!` 相对仓库根的深度；`issue/index.md` 的目录树与第三节；各卡的目标文件；两份 README。
3. 依赖方向写死在第三节的规则里并由人核对：`sdk/` 只在自己内部依赖；`builtin/` 与 `app/*` 只依赖 `sdk/`；`tool/` 不依赖 `sdk/`；`dev/` 不依赖 `sdk/` 与 `tool/`。
4. 补丁规则进 `patch/rule/`，`ruleRegistry.js` 的 `MODULE_LI` 加上 `rule/` 前缀；一个上游子系统一个文件，文件名与模块的 `id` 前缀一致。
5. 应用目录的形态在这里定下来，1407 的模板照它生成：一个应用是一个包（`web0_app_<名字>`，`cdylib` 加 `rlib`），清单 `web0.nt`、页面 `ui/`、图标 `asset/logo.svg`、视觉测试 `test/` 并列；一个应用带多个插件时，包放在 `plugin/<名字>/`，应用目录本身不再是包。

## 三、测试

- `./test.sh` 全绿。
- `git status --short` 里被搬的文件都是 `R`；`git diff -M --stat` 对已跟踪的文件只有路径变化。
- `bun tool/issueRefCheck.js` 与 `bun tool/issuePlanCheck.js` 零错误。

2026-12-08 实测：

- `./test.sh`：JS 70 个、Rust 42 个全过；`cargo +nightly clippy --workspace --tests --all-targets` 只有 `plugin_derive` 那条已知的未使用依赖告警。
- 三个检查器：plan 84 张卡 0 错，ref 988 处引用坏 0（待建 39），feature 0 错；`bun patch.js --check` 14 条全部已打。
- `git status`：`crate/sdk/` 下 14 个已跟踪文件是 `R`，`patch/buildMount.js` 是 `R`。搬家时不得不改的内容有三处：三个 `Cargo.toml` 的 `homepage`、`buildMount.js` 的相对导入、`plugin_sys/tests/layout.rs` 的相对深度。`crate/cfg` 那时在 HEAD 里还没跟踪（1402 的新文件），所以显示为 `A` 而不是 `R`；`plugin_sys` 的 `README.md` 与 `tests/` 在 0301 里重写过多，git 认不出是改名，显示为删加。
- 「纯搬家自成一个提交」没有完全做到：搬家时工作区里还有 0201、1402、1403 的未提交改动，后来和搬家混在了一起，提交时只能按目录切，建议写在 `todo.md`。
- 审查子代理按 `./skill/js.md` 复核了全仓的旧路径引用（只剩这张卡对照表的左列）与依赖方向（`tool/` 不依赖 `sdk/`），没有遗漏；顺手补上了 `script/build.js` 缺的可执行位。

## 四、相对参考路径

- ./issue/index.md
- ./tool/issueRefCheck.js
- ./skill/js.md

## 五、验收标准与执行命令

- 搬完立刻能开发：`cargo +nightly clippy --workspace` 与 `./test.sh` 不需要任何临时修补就通过。
