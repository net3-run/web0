# 2516 patch 引擎收口：登记校验、add 单读单写、漂移候选单趟

目标包: patch, script
目标文件: ./patch/lib/ruleRegistry.js, ./patch/patch.test.js, ./patch/lib/patchPlan.js, ./patch/lib/drift.js, ./patch/lib/patchReport.js, ./script/lib/pluginBuild.js, ./script/pluginBuild.test.js
前置依赖: 0104, 2304

## 一、闭环目标

四处小而确定的收口，都在工具链的常规路径上。

- 漏登记：`patch/rule/` 下的规则文件必须出现在 `MODULE_LI` 里才会运行。漏登记时 `bun patch.js --check` 照样通过，树没被补却报「applied」，是静默漂移。
- add 规则重复工作：模板的哈希在计划里算过之后，`fileState` 又整读模板重算一次；新增文件在 `copyFile` 之后又被 write 循环原样再写一遍。0601 到 0606 的文件级 add 落地后，这是 `--apply` 的主路径。
- 漂移诊断：`candLi` 对整文件做滑窗，每个窗口重建文本、重新分词建 Set，最后对全部候选全量排序只取前三；上下文报告对每个命中各切一次全文。
- cargo 输出：`artifactOf` 对 JSON 输出的每一行先完整解析再按 `reason` 丢弃，`--watch` 下每次重编都全量解析。

## 二、核心设计与规范要求

1. `patch.test.js` 加一条一致性测试：`patch/rule/` 的目录清单与 `MODULE_LI` 的集合完全相等，顺序仍由 `MODULE_LI` 定。
2. 模板只在计划里整读一次、哈希只算一次，`fileState` 只读目标，拿目标的哈希与这份模板哈希比较：判「已应用」的基准仍是当前模板，0104 §10 的各分支不变，模板变更照样传播到没被后续规则改过的已落地文件。`patchApply` 的 write 循环跳过「新增且后续规则没改过」的文件。
3. `candLi`：按行预分词一次，滑窗用 token 到计数的增量加入与移出，前三用有界选择替代全量排序；上下文报告接收已切分的行数组与行首偏移表，`patchPlan` 处理一份、多规则共享。
4. `artifactOf` 在解析前用子串预筛 `compiler-artifact`。
5. 现有的漂移上下文输出与 `candLi` 的断言逐字节不变。

## 三、测试

- `bun test --path-ignore-patterns='engine/**' patch/ script/` 全过（裸的目录参数会被 bun 按子串匹配扫进 `engine/src/third_party/**` 的上游测试）。新增：未登记的规则文件被报错；add 之后没有后续编辑时只落一次盘；模板改了而目标没被后续规则改过时重落新模板；含大 `compiler-message` 行的 cargo 输出解析结果不变。

## 四、相对参考路径

- ./patch/lib/ruleRegistry.js:17
- ./patch/lib/patchPlan.js:61
- ./patch/lib/patchPlan.js:148
- ./patch/lib/drift.js:52
- ./patch/lib/patchReport.js:19
- ./script/lib/pluginBuild.js:141

## 五、验收标准与执行命令

- `bun test --path-ignore-patterns='engine/**' patch/ script/` 全过。
- `bun patch.js --check` 在当前源码树上的输出与改前逐字一致。

### 实现记录（2026-12-17）

#### 二.1 登记校验

`patch/lib/ruleRegistry.js:17` 把 `MODULE_LI` 改为导出；`patch/patch.test.js:636` 新增用例：`readdir(patch/rule)` 的 `.js` 清单与 `MODULE_LI` 比对集合，两个方向的差集都断言为空（漏登记、多登记都报）。用例名与注释只主张集合相等，不校验顺序，规则顺序仍由 `MODULE_LI` 定。红/绿：守卫型用例，当前目录与登记一致故绿；把任一方向人为破坏即红，失败信息直接给出文件名。

#### 二.2 add 单读单写

判「已应用」的基准是当前模板。`patch/lib/patchPlan.js:148-153`：计划阶段对 add 的模板整读一次（其文本供 record、后续规则与落地用），`template_sha = sha(template)` 算一次，作为参数传给 `fileState`；`patchPlan.js:61-74`（`fileState`）把目标整读一次，`dest === template_sha` 判已应用，`record.after !== template_sha` 判模板已挪而未打，其余由同文件后续规则定——判定分支与 0104 §10 一致，`record.after` 只作「上次写出的模板」的对照值，不做基准。`patchPlan.js:163`：add 分支 `file_map` 的 `orig` 由 `null` 改为 `template`——write 循环的 `text !== orig` 判断随之天然跳过「新增且后续规则没改过」的文件，`patchApply` 本体零改动；`orig` 语义注释同步改为「运行起点的内容，add 即模板」。I/O 计数来源（按代码路径逐项点数，每次 add、无后续编辑）：`--apply` 落地 2R+2W → 2R+1W（计划模板读 + copyFile 的读与写；write 循环的原样重写被跳过）；重跑 `--apply`/`--check` 全已应用时 2R → 2R、模板哈希 1 → 1，这条路径上工作量没有变化（旧实现在 `dest === sha(template)` 命中时也只哈希一次），哈希的节省只出现在「模板已挪 / 待定」的路径（旧实现在那里对模板再哈希一次）。墙钟（3000 条 add，与 git HEAD 旧实现交错、各取最小）：落地 1371 → 1177 ms；重跑 460 → 388 ms 是噪声，不归因于本改动。

#### 二.3 漂移候选单趟与切分共享

`patch/lib/drift.js:52`（`candLi`，签名与返回不变，`CAND_TEXT` 仍为窗口拼接串，被 `script/chromiumBump.test.js:221` 的断言钉死）：行分词一次并 intern 成整数 id（`idOf`，进程级一张表），窗口滑动的每一步只对进出的一行做 `Int32Array` 计数的增减（`count_li`，同时维护窗口去重 token 数、非空行数、命中锚点 token 数三个量），前三用 `topKeep` 有界插入替代全量排序，列表满且分数不胜出时直接跳过，只有幸存的三个窗口才 join 成文本。`patch/lib/patchPlan.js:76`（`lineSplit`）产出行数组与行首偏移表，按文件内容缓存在 `entry.split`（文本引用失效），`patchPlan.js:206-212` 挂到漂移 item；`patch/lib/patchReport.js:8`（`lineNo`）改二分偏移表，`ctxLi`（`:19`）收切分后的行数组与偏移表，`reportLi`（`:54`）从 item 取用，一文件的多次漂移共享一次切分。墙钟（40 万行 / 33MB 文件，交错 min of 9）：3 行锚点 1113 → 489 ms，1 行锚点打平（787 vs 799 ms，机器有并行构建噪声）。

#### 二.4 artifactOf 子串预筛

`script/lib/pluginBuild.js:141`：`startsWith('{')` 换成 `line.includes('compiler-artifact')`，JSON 解析只发生在含该子串的行；解析后的 `msg.reason` 精确校验保留。`script/pluginBuild.test.js:652` 新增用例：20 万字符的 `compiler-message` 行与截断的伪 artifact 行都不影响解析结果。

#### 二.5 逐字节不变的验证

留底：改前把旧实现快照到 `/tmp/web0-2516-old`（旧 `patch/`+`lib/`），并写 `/tmp/web0-2516-receipt.js`：同一夹具（12 万行重复 GN 文本 + patch.test 同款 C++ 摘录）分别过旧/新 `candLi`（1 行/3 行/正则锚点、total 1/3/5、空文本、无 token 文本）与旧/新 `patchCheck`（缺锚点、expect 不符两文件四规则），输出各 232 行逐字节 `diff`，一致；另跑 800 组随机文本×随机锚点×5 档 total 的深比较，全部相等。改后 `bun patch.js --check` 输出与改前逐字一致；`reportLi` 既有断言（`patch.test.js`、`chromiumBump.test.js`）未动一行。

#### 新增用例

- `every file of patch/rule is a listed module and no module is gone`（patch.test.js:636）：守卫型，现绿。
- `an add without a later edit puts its file down once`（patch.test.js:651）：模板设 0444，copyFile 保留权限位，write 循环若重写必 EACCES——pre-2516 实现实测抛 EACCES（红），新实现过（绿）。
- `a template that moved lands again while no later rule edited the file`（patch.test.js:670）：模板改了、目标没有被后续规则改过 → 判未打并重落新模板，记录的 `after` 随新模板刷新；重落那一次同样以 0444 模板证明只落一次盘——pre-2516 实现实测在重落时抛 EACCES（红），新实现过（绿）。
- `the artifact line is skimmed out of a cargo output with a long message`（pluginBuild.test.js:652）：旧实现同样通过（结果不变是本卡要求），新实现跳过长行解析。

两条 0444 用例的红绿以文件系统尊重权限位为前提（root 下不红）；它们的正向断言（落盘内容、返回码、状态）在任何环境都成立。

#### 门禁

- `bun test --path-ignore-patterns='engine/**' patch/ script/`（8 个文件）：134 pass / 0 fail（基线 130 + 新增 4；`an added file follows its template and refuses a file that is not ours` 恢复原断言后原样通过）。命令带 `--path-ignore-patterns='engine/**'` 的原因：bun 会把裸的 `patch/`、`script/` 按子串匹配扫到 `engine/src/third_party/**` 的上游测试（jasmine、google-protobuf 缺依赖，70 个失败全在那里），照 `./test.sh` 的写法排除 `engine/**` 后恰好只跑 patch 与 script 两个目录的 8 个测试文件。
- `bun patch.js --check`：`patch: 25 rules, unapplied 0, applied 25`，与改前逐字一致，exit 0。
- `bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`（bad 0）、`bun tool/featureMatrixCheck.js`（errors 0）过。
