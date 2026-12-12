# 1201 Chrome 自动升级与漂移检测脚本

目标包: script, patch, tool
目标文件: ./script/chromiumBump.js, ./script/chromiumBump.test.js, ./patch.js, ./patch/lib/patchPlan.js, ./patch/lib/patchReport.js, ./patch/lib/drift.js, ./tool/featureMatrixCheck.js, ./tool/lib/featureCheck.js
前置依赖: 0103, 0104, 0605, 0701

## 一、闭环目标

升级工具把「查最新 Stable、同步到 tag、发现锚点漂移、核对参数是否真的被上游读取」串成一条命令：`bun script/chromiumBump.js --check-only` 只比对与报告，`--sync` 才动源码树，`--build` 才试编。默认不动树、不编，几秒内给出结论；试编是显式的长时间步骤。

## 二、核心设计与规范要求

1. 版本查询与钉法：查 Chromium 发布通道的最新 Stable，与 `engine/chromium.ver` 比对；一律钉 `refs/tags/<ver>`，同一版本号对应多个提交，发行 tag 才是要的那一个。`--tag <ver>` 跳过网络查询，离线可用。查询失败按数值错误码退出，不猜版本。
2. 同步复用 0103 的现成实现，不另写一套：`script/lib/syncPlan.js` 的 `stepLi` 是那五步（浅取 tag、`gclient sync --no-history --force --reset --nohooks`、`git clean -ffd`、`gclient runhooks`、`ensure_bootstrap`），`script/lib/syncRun.js` 的 `syncRun(ENGINE_DIR, [[OPT_SYNC, true], [OPT_TAG, tag]])` 直接跑。`--sync` 成功后才写 `engine/chromium.ver`；失败保持旧值，下一次 `build_key` 不会指向不存在的树。
3. 漂移候选（`patch/lib/drift.js`）：`bun patch.js --check` 判 `ST_DRIFT` 时，对锚点所在文件逐行做相似度匹配（归一化编辑距离或词元 Jaccard 皆可），报出最接近的 3 行、行号、相似度与文件；字符串锚点与正则锚点都支持。相似度只用于定位，不自动改规则。报告由 `patch/lib/patchReport.js` 统一排版，`patchCheck` 仍在 `patch/lib/patchPlan.js`，不新建 `patchCheck.js`。
4. 上游只读相关改动（`patch.js --upstream-diff <旧 tag>`）：从 `patch_state.json` 与规则表收集被补丁的 `file`，`git -C engine/src fetch --tags` 后跑 `git diff --stat <旧 tag>..HEAD -- <那些文件>`；`--full` 输出完整 diff。只列被补丁的文件，其余上游改动与我们无关。
5. 参数生效核对（`tool/featureMatrixCheck.js` + `tool/lib/featureCheck.js`）：每个带 `arg_li` 的特性，至少要被 `engine/src` 里某个 `BUILD.gn` 或 `.gni` 读取；读不到的标成「设了白设」并列出参数名。`web0_*` 目前只进 buildflag 头、没有上游文件读它，整类只报一次，不逐特性刷屏。默认只警告并保持退出码 0，`--strict` 才把未生效当错误（5）；源码树不在时跳过这一步并说明，不报错。这样现有的 `featureMatrixCheck` 不会因为已知未生效项把全仓校验搞红。
6. 试编是显式步骤：`--build` 依次跑 `preset-minimal`、`preset-standard`、`preset-full`、`preset-full,jit`，命令是 `bun script/build.js --features <列表>`，打印每个 `build_key`，首个失败即停。默认 `--check-only` 不编。四档都是全量构建，按小时计，不进 CI 的每次提交。
7. 退出码常量化：0 报告已产出（默认），2 参数错，3 版本查询失败，4 有漂移且用了 `--strict`，5 参数未生效且用了 `--strict`，6 同步失败，7 试编失败。`./skill/js.md` 的命名、`_li`、无 `class`、无 `.then()` 照办。

## 三、测试

- 版本与 tag：`refs/tags/` 拼装、四段版本号校验、`--tag` 离线路径；查询失败给非零退出码。
- 漂移夹具：锚点被上游改掉一行，报告里有候选行、行号与相似度，候选正是改后的那一行；锚点命中 0 次与命中次数不符都判 `ST_DRIFT`。
- 上游 diff：临时 git 仓库里两个 tag 之间改三个文件，只有被规则点名的那个出现在输出里；`--full` 才有 diff 正文。
- 参数生效：夹具里一个参数被 `.gni` 读取、另一个没有，默认报告只点名后者且退出码 0，`--strict` 退出码 5；没有源码树时跳过并打印原因。
- 命令编排：用 PATH 上的假 `bun` 验证 `--build` 的四条 `script/build.js` 命令与顺序，不真编。

## 四、相对参考路径

- ./engine/src/chrome/VERSION:1
- ./script/lib/syncPlan.js
- ./script/lib/syncRun.js
- ./patch/lib/patchPlan.js
- ./tool/lib/featureCheck.js
- ../git/thorium/chromium_sync.py:174
- ../git/thorium/chromium_sync.py:401
- ../git/thorium/chromium_sync.py:465

## 五、验收标准与执行命令

- `./test.sh` 全绿；`bun tool/featureMatrixCheck.js` 零错误。
- `bun script/chromiumBump.js --check-only --tag 161.0.8207.0` 在本机几秒内给出「无新版本 / 补丁状态 / 参数核对」三段报告，退出码 0；`--strict` 在有漂移或参数未生效时返回 4/5，供 CI 用。
- `bun script/chromiumBump.js --sync --tag <ver>` 与 `--build` 是人工或 CI 的长步骤，不在本机验收：前者会重写源码树，后者四档全量构建。

### 甄别记录（2026-12-12）

- 分类 **A**（`--build` 的四档试编是 C 类人工/CI 步骤）：脚本、漂移候选、上游 diff 与参数核对都是纯工具与夹具，本机分钟级可验收，不重编引擎；`--build` 只是可选的验证开关，等 0605/0701 与源码树就绪后人工跑。
- 前提核对：`script/chromiumBump.js`、`patch/lib/drift.js`、`patch.js --upstream-diff` 都不存在，属本卡新增；`patch/lib/patchCheck.js` 不存在，`patchCheck` 在 `patch/lib/patchPlan.js`，目标文件已改；`script/lib/syncPlan.js`/`syncRun.js` 已实现 0103 的五步，直接复用，不从 thorium 重抄；`tool/featureMatrixCheck.js` 与 `tool/lib/featureCheck.js` 在，但只核对矩阵，参数生效核对是本卡新增。
- 依赖现状：前置的 0605、0701 都还在 `issue/todo/`，规则目录目前只有 `buildMount.js`、`contentGn.js`、`singleProcess.js` 三个模块。漂移与 diff 的测试用这三个模块的夹具即可，不阻塞；`--build` 等 0605/0701 落地后再跑。
- 修订：删掉「自动触发三档预设试编」的默认行为，改成显式 `--build`；删掉新建 `patchCheck.js` 的写法；补上离线 `--tag`；验收只保留本机可跑的三条命令与明确的人工/CI 步骤。
- 顺序：本卡先做 `--check-only`、漂移候选与参数核对（本机，分钟级），`--sync`/`--build` 等源码树与 0605/0701 就绪后人工执行；A 类工作只到 `--check-only` 与测试全绿。
