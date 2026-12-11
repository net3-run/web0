# 0108 仓库工具、构建脚本与规划文档的审查修订

目标包: 根工作区, patch, tool, script
目标文件: ./script/lib/syncRun.js, ./script/lib/gnRun.js, ./script/lib/build.js, ./script/chromiumSync.js, ./patch.js, ./lib/arg.js, ./lib/cmd.js, ./embed/BUILD.gn, ./skill/js.md, ./script/build.test.js, ./script/gnGen.test.js, ./script/chromiumSync.test.js, ./patch/patch.test.js, ./issue/index.md, ./issue/todo/14_app_scaffold_cli/1401_engine_lib_entry.md, ./issue/todo/10_platform_android/1001_android_surface_host.md, ./issue/todo/11_platform_ios/1102_ios_uiview_metal.md, ./issue/todo/07_trim_tier_c_deep/0701_net_http_strip.md, ./issue/done/16_main_script_capability/1604_startup_lifecycle.md, ./issue/done/15_demo_offscreen_automation/1505_app_sysinfo.md, ./issue/done/13_window_tray_host/1305_plugin_tray_demo.md
前置依赖: 0102, 0103, 0105, 0201

## 一、闭环目标

两个审查会话对 script/、tool/、lib/ 与规划文档的意见在本卡收口：同步与构建脚本的两处正确性缺陷（版本文件提前写回、gn gen 失败留残壳）修掉，脚本公共库的重复与规范项清掉，`embed/BUILD.gn` 的重复依赖去掉，`issue/index.md` 与一批卡片里和实现相矛盾或已过期的说法改到与现状一致。只改文字与脚本，不改行为语义。第十节的参数序、`cap` 形态等措辞按 1307 卡里已写死的设计结论执行（见第 9 条最后一条）。

## 二、核心设计与规范要求

除注明外，位置按符号给出，落地时按符号找。

正确性：

1. `--tag` 提前写回版本文件：`script/lib/syncRun.js` 的 `syncRun` 在 `if (tag !== pinned) await write(ver_path, tag + '\n')` 处把 `--tag` 的版本写进 `engine/chromium.ver`，位置在 gclient 检查之后、init 与 sync 各步骤之前。同步中途失败后，版本文件与源码树指向不同的提交，下一次构建的 `build_key` 就错了。改法：写回挪到 `tagCheck` 通过、步骤全部成功之后的收尾处，失败路径不碰版本文件。验：失败注入后读 `chromium.ver` 应仍是钉住的版本。
2. `gn gen` 失败不清理：`script/lib/gnRun.js` 的 `gnRun` 写完 `args.gn` 后调 `gnVerify`，非零退出时直接返回错误元组，不删除本次新建的 `engine/out/<build_key>/`（仓库根出现过的空壳目录即此类残渣，审查会话已手工删掉一处）。改法：`gnVerify` 非零时删除本次新建的构建目录（只删本次新建的，不动已有目录），再按原错误码返回。

可延后（清理与规范，先修正确性两条）：

3. `script/chromiumSync.js` 的入口没有 try/catch：`syncRun` 抛异常（如 `chromium.ver` 缺失时 `read` 抛）时打印裸栈退出，不符合 skill/js.md 的数值错误码口径。把步骤异常归一为错误码加 `errExit`。
4. `argParse` 吞掉以 `-` 开头的下一个参数：`lib/arg.js` 的 `argParse` 在选项期待值时 `const value = arg_li[++idx]` 不检查值是不是选项，`--tag --init` 这类排布把 `--init` 当成了值。改法：下一个参数以 `-` 开头且不是负数时不当作值，或要求 `--tag=<值>` 形式，行为写进 USAGE。
5. 错误输出流不一致：`lib/arg.js` 里 `errLiShow` 打 stdout（`console.log`）、`errExit` 打 stderr。错误一律走 stderr；verbose 的提示性输出可留在 stdout，口径写进函数注释。
6. 「从 `opt_li` 收集某键的全部值」两份：`patch.js` 的模块收集（`opt_li.flatMap(([key, value]) => key === OPT_MODULE ? [value] : [])`）与 `script/lib/build.js` 的 `ninjaTargetLi` 各写一遍，提到 `lib/arg.js`（或 `lib/` 的公共处），两处改调。
7. `embed/BUILD.gn` 的重复依赖：`mac_app_bundle("web0")` 的 `deps` 列 `:web0_plugin_example`，`bundle_deps` 的 `bundle_data("web0_plugin_example_data")` 的 `public_deps` 又拉同一个目标。删掉 `deps` 里的直接依赖，留 `bundle_data` 一条。
8. skill/js.md 口径的系统性偏离（结论：改规范，不改实现）：skill/js.md 第 33 行「接口禁用对象返回」与第 38-39 行「可选参数按位置平铺」对不上既存接口——`lib/cmd.js` 的 `cmdRun(cmd_li, cwd, is_show, env)` 等约 7 处位置可选参数；tool/ 与 patch/ 的 `ruleState`、`patchPlan`、`issueRefCheck`、`issueCard`、`buildPlan` 等对象返回。改法：修订 skill/js.md 相应条款，写明「新代码遵循多值返回数组与下标常量、可选参数按位置或末尾配置数组；既存 tool/ 与 patch/ 的已发布接口按原形态保留」。理由：翻改约 7 处签名与 5 个对象返回接口是纯机械 churn，调用点与测试遍布 script/、tool/、patch/，零行为收益、回归风险为正；规范为新代码把关即可。这符合「一次改齐成本明显不合理时改规范并写明理由」。
9. 规划文档对齐（全部只改文字，不改行为；`todo.md` 由主控收尾时整体重写，本卡不碰）：
   - `issue/index.md` 第 3 行开头仍写「客户端加载本地文件或网址就能启动」，与第十节「应用的入口是一个主脚本」矛盾：按 0208 的口径改写开头，入口是启动脚本，页面由它 `open`/`load`。
   - `issue/index.md` 第三节第 4 条与第二节的目录树把 `web0:window`/`web0:app` 写成 `crate/builtin/window`、`crate/builtin/app` 的 Rust 插件；实际 `crate/builtin/` 只有 tray，窗口与应用模块是 `embed/plugin/builtin.cc` 的内置模块（1303 落地）。按实现改写，理由：窗口与应用模块依赖 V8 模板与宿主服务胶水，属第三节第 10 条「留 C++」的范围；若主控决定回到 Rust crate 方向，要改的是实现而不是这段文字，此时把理由写回本卡。
   - `issue/index.md` 第三节第 10 条把「插件宿主的登记表、重名校验与导入解析（0302）」「窗口管理器的簿记（1301）」列在「用 Rust」下；两者均已按 C++ 归档，把这两项移出 Rust 清单。
   - `issue/index.md` 第三节第 3 条「web0_plugin_derive 只依赖 web0_plugin」不实：实际依赖 proc-macro2、quote、syn，web0_plugin 只是 dev-dependencies（见 crate/sdk/plugin_derive/Cargo.toml）。改写，并同步第 8 条的依赖方向描述。
   - 卡片勘误：1401（入口写「启动脚本或页面」，去掉页面分支）；1001 与 1102（删「`start` 是页面时直接加载它」）；0701（目标文件行写的 protocol_factory.cc 连同 embed/core/ 目录都不存在，按现行目录 embed/client、embed/plugin 改写）；1604（第 7 条把 `window.open` 引到 0207，改引第十节第 4 小节与 1602）；1505（done，进度一节的「等 0303、0305、0306、0205」全部已归档，改为现状描述）；1305（done，实现记录里「UI 任务只做一次拷贝」与实际的两次拷贝不符，按两次拷贝的口径更正；代码注释的同步在 1307，本卡只改卡面）。
   - 第十节的措辞按 1307 设计待定的结论执行（1307 已把结论写死，本卡照抄改文字，代码不动）：`web0:window` 的参数序写作 `move(x, y, win?)`、`boundsSet(opts, win?)`、`shapeSet(opts, win?)`、`on(kinds, cb, win?)`；`cap` 写作随模块导出的冻结快照对象而非函数；鼠标穿透统一为 `accept_events` 与 `forward_mouse` 开关；托盘保活的 ABI 入口与 `app://` 的安全姿态按 1307 标注的「待用户拍板」表述，不写成已定。

## 三、测试

- `argParse`：`--tag --init`、`--tag=<值>`、缺值、值为负数四种排布的用例，进 `script/gnGen.test.js`。
- `gnRun` 失败清理：`script/build.test.js` 补一个 `gnVerify` 失败的桩用例，断言本次新建的构建目录被删、退出码不变。
- 文档条目（第 9 条）：`bun tool/issuePlanCheck.js` 与 `bun tool/issueRefCheck.js` 0 错误；0701 的目标文件行改完后 refCheck 必须能解析。
- 其余清理条目由现有测试守护：script/ 与 patch/ 的 `.test.js` 全绿。

## 四、相对参考路径

- ./skill/js.md
- ./lib/arg.js
- ./lib/cmd.js
- ./script/lib/featureTable.js

## 五、验收标准与执行命令

- `bun test script/build.test.js script/gnGen.test.js script/chromiumSync.test.js` 与 `bun test patch/patch.test.js` 全绿。
- `bun tool/issuePlanCheck.js` 与 `bun tool/issueRefCheck.js` 0 错误。
- `bun script/build.js --features <任一已有组合>` 走一遍 gnRun 路径，确认失败清理与版本文件写回时机正确。
- `./test.sh` 全绿。

### 甄别记录

- 全部条目逐条核实成立：第 1 条（syncRun 的写回仍在各步骤之前，`write(ver_path, …)` 现位于 gclient 检查后）；第 2 条（gnVerify 失败路径无清理）；第 3 条（chromiumSync 顶层无 try/catch）；第 4 条（argParse 的 `++idx` 取值不查 `-`）；第 5 条（errLiShow 用 console.log）；第 6 条（patch.js 与 ninjaTargetLi 两份 flatMap）；第 7 条（deps 与 bundle_data 双重依赖）；第 9 条（index.md 开头、第三节第 3/4/10 条、目录树与各卡片的原提法全部仍在，0701 的 embed/core/ 目录不存在）。
- 删除：第 9 条原「1306 验收里的 web0 CLI 是 1407 的产物」子条——1306 卡面已无该提法（验收按 `--test ./app/pet/main.js` 写），不再成立；1306 里 `cap()` 的提法改由 1307 的设计结论联动。
- 改判：第 8 条从「需拍板后改齐或改规范」改判为「修订 skill/js.md」，理由写在条目里；第 9 条补目录树行与 Cargo.toml 佐证两处定位，并新增第十节措辞的执行子条（与 1307 的交接）。
- 目标文件新增 `./skill/js.md`（第 8 条）。无未核实条目。
