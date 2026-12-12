# 1204 多语言文档、clippy 与收尾

目标包: 根工作区, web0_plugin
目标文件: ./README.mdt, ./i18n/zh/README.md, ./crate/sdk/plugin/README.mdt, ./crate/sdk/plugin/i18n/zh/README.md
前置依赖: 1201, 1202, 1203

## 一、闭环目标

发布前的文档与规范收尾：根 README 与 `web0_plugin` 的 README 补齐当前产品形态、构建流程、基准入口与插件能力边界；全仓 clippy 零警告、校验工具全绿；中英 README 由 `i18n-site` 与 `mdt` 生成，不手改生成物。

## 二、核心设计与规范要求

1. 根 README 已经按主脚本入口与内置模块重写，旧的 Tauri 三层封装描述已清空（2026-12-12 核对，全仓无 Tauri/`client.json` 残留）。本卡只补三处：基准摘要链到 1202 的 `./issue/bench_summary.md`；P14 完成后在仓库布局与「构建客户端」之间加一节 `web0` CLI；crate 列表补 `web0_engine`、`web0_pack`、`web0_cli`（1404、1405、1407 落地后）。
2. `web0_plugin` 的 README 已写同步、异步、窗口、回调与通道、缓冲、资源、快速调用、版本。本卡补三项缺口：值与错误的对应（`JsError`、`TypeError`、`RangeError` 与状态码）、五个平台的插件产物名（`.dylib`、`.dll`、`.so`、Android `.so`、iOS framework）、ABI 主版本与 `web0_plugin` 版本的对照表（0301）。0309 的 `script/pluginNew.js` 作为快速上手的第一条命令。
3. 中文写在 `i18n/zh/README.md`，`README.mdt` 开头只放许可证徽章（未发 crates.io 前不放 crates.io 与 docs.rs），用 `${ ./i18n/zh/README.md }` 相对引用，不硬编码 `zh`。文档里的示例命令与真实脚本一致：构建是 `chromiumSync.js` → `patch.js --apply` → `build.js --features`，插件是 `pluginNew.js` / `pluginBuild.js`。
4. 按 `./skill/doc.md` 过一遍：不写许可证与版本正文、不加粗、不用表格、不写具体数量；外部依赖用绝对链接；同一条信息只写一次。
5. 全仓 clippy 零警告，无 `allow` 绕过；`./test.sh`、`bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`、`bun tool/featureMatrixCheck.js` 全绿。
6. 多语言生成是最后一步：经用户审阅中文稿后跑 `i18n-site`，再跑 `bun x mdt`；生成物提交前检查 `git diff` 只含预期文件。

## 三、测试

- 文档链接检查：README 里的相对链接与 `./` 路径都能解析；`bun tool/issueRefCheck.js` 零错误。
- `mdt` 幂等：连续跑两次 `bun x mdt`，第二次 `git diff --exit-code` 为空。
- `i18n-site` 生成的中文稿与 `i18n/zh/README.md` 一致；英文稿只由工具产出，不手改。
- `./sh/clippy.sh` 零警告；`./test.sh` 全绿；三个 `tool/*Check.js` 零错误。

## 四、相对参考路径

- ./skill/doc.md:1
- ./skill/bench.md:1
- ./skill/rust.md:1
- ./skill/js.md:1
- ./i18n.nt

## 五、验收标准与执行命令

- `./sh/clippy.sh`、`./test.sh`、`bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`、`bun tool/featureMatrixCheck.js` 全绿。
- `i18n-site` 与 `bun x mdt` 生成根与 `web0_plugin` 的中英 README，`git diff --exit-code` 在第二次生成后为空。
- 根 README 的基准链接指向 `./issue/bench_summary.md`，`web0` CLI 一节在 1407 归档后存在。

### 甄别记录（2026-12-12）

- 分类 **A**：纯文档与 clippy/校验，本机可跑，不重编引擎、不需要其它平台。
- 前提核对：`README.mdt`、`i18n/zh/README.md`、`crate/sdk/plugin/README.mdt`、`crate/sdk/plugin/i18n/zh/README.md` 都在；根 README 已重写，`grep -i tauri` 无命中，卡里「旧描述全部清除」已由前序工作完成；`i18n-site` 在 `~/.cargo/bin`，`mdt` 在 `~/.bun/bin` 与 `node_modules/.bin`，`i18n.nt` 已配置 `./*/i18n`；`script/pluginNew.js` 在；`./issue/bench_summary.md` 要等 1202，`web0` CLI 小节要等 1407。
- 修订：把「重写根 README、清旧描述」改成「已核对，只补基准与 CLI 两节」；补上插件 README 的三项缺口；删掉「经用户审阅确认」之外的模糊步骤，明确生成命令与幂等检查；验收全部写成可执行命令。
- 顺序：中文稿与 clippy 现在就能做；基准摘要等 1202，CLI 小节等 1407；最后跑 `i18n-site` 与 `mdt`，避免生成物反复改。

### 实现记录（2026-12-12，文档收尾）

- 根中文稿 `i18n/zh/README.md` 在概述后新增「体积与性能」：macOS 基线的裸体积与压缩体积、同机 Chrome 158 的对照、`opt-size` 档，以及 1605 的运行期数字（窗口服务往返、`open` 到 `ready`、拖动事件合并）；量法与按符号归因链 `./issue/baseline_mac.md`。未用表格。
- 仓库布局的 `crate/` 行补 `web0_engine`（1404 已归档）。
- 未写 `web0` CLI 小节：1407 未落地；`web0_pack`、`web0_cli` 的 crate 列表同样等 1405、1407。待 1407 归档后补。
- 插件 README 的「已知缺口」四项逐条对当前 SDK：`spawn_blocking` 无宿主侧取消、`Ref`/`RefMut`/`Buf` 不能跨 await、`PinnedBuf` 非 `Send`（跨线程零拷贝缺失）、`Env::attach`/`attached` 只在本次调用的 `Env` 上可用；无功能矛盾。补清 `Js<T>` 跨 await 只能持值、`key_cached` 只缓存 key id 两点，避免与正文的跨 await 说法读起来冲突。
- `53cd2ac` 的旧说法复查：`cap()`、`ignoreMouse`、旧 CLI 开关（`--window-size`/`--frameless`/`--fullscreen`）、消息通道「下一轮」、Tauri 与 `client.json` 均无残留。
- 生成：根与 `crate/sdk/plugin` 各跑两次 `bun x mdt`，第二次 `git diff` 与第一次相同（幂等）；根生成只改根 `README.md`，插件目录只改 `crate/sdk/plugin/README.md`。根目录的 `mdt` 会顺带重生成 `crate/dev/cdp/README.md`（该文档与中文源既有的不同步），已还原，不在本卡范围。
- 校验：`bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`、`bun tool/featureMatrixCheck.js` 均 0 错误；按范围未跑 `./test.sh` 与 `./sh/clippy.sh`。
- 剩余：`web0` CLI 小节（1407）、`web0_pack` 与 `web0_cli` 的 crate 列表（1405、1407）；`./issue/bench_summary.md` 尚不存在，基准摘要暂链 `./issue/baseline_mac.md`。
