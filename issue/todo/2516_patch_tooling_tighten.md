# 2516 patch 引擎收口：登记校验、add 单读单写、漂移候选单趟

目标包: patch, script
目标文件: ./patch/lib/ruleRegistry.js, ./patch/patch.test.js, ./patch/lib/patchPlan.js, ./patch/lib/drift.js, ./patch/lib/patchReport.js, ./script/lib/pluginBuild.js, ./script/pluginBuild.test.js
前置依赖: 0104, 2304

## 一、闭环目标

四处小而确定的收口，都在工具链的常规路径上。

- 漏登记：`patch/rule/` 下的规则文件必须出现在 `MODULE_LI` 里才会运行。漏登记时 `bun patch.js --check` 照样通过，树没被补却报「applied」，是静默漂移。
- add 规则双读双写：`fileState` 先读模板算哈希、再读目标比对，而 `record.after` 本身就是模板的哈希；新增文件在 `copyFile` 之后又被 write 循环原样再写一遍。0601 到 0606 的文件级 add 落地后，这是 `--apply` 的主路径。
- 漂移诊断：`candLi` 对整文件做滑窗，每个窗口重建文本、重新分词建 Set，最后对全部候选全量排序只取前三；上下文报告对每个命中各切一次全文。
- cargo 输出：`artifactOf` 对 JSON 输出的每一行先完整解析再按 `reason` 丢弃，`--watch` 下每次重编都全量解析。

## 二、核心设计与规范要求

1. `patch.test.js` 加一条一致性测试：`patch/rule/` 的目录清单与 `MODULE_LI` 的集合完全相等，顺序仍由 `MODULE_LI` 定。
2. `fileState` 先读目标，目标哈希等于 `record.after` 即判已应用，省掉模板整读；`patchApply` 的 write 循环跳过「新增且后续规则没改过」的文件。
3. `candLi`：按行预分词一次，滑窗用 token 到计数的增量加入与移出，前三用有界选择替代全量排序；上下文报告接收已切分的行数组与行首偏移表，`patchPlan` 处理一份、多规则共享。
4. `artifactOf` 在解析前用子串预筛 `compiler-artifact`。
5. 现有的漂移上下文输出与 `candLi` 的断言逐字节不变。

## 三、测试

- `bun test patch/ script/` 全过。新增：未登记的规则文件被报错；add 之后没有后续编辑时只落一次盘；含大 `compiler-message` 行的 cargo 输出解析结果不变。

## 四、相对参考路径

- ./patch/lib/ruleRegistry.js:16
- ./patch/lib/patchPlan.js:59
- ./patch/lib/patchPlan.js:262
- ./patch/lib/drift.js:25
- ./patch/lib/patchReport.js:8
- ./script/lib/pluginBuild.js:142

## 五、验收标准与执行命令

- `bun test patch/ script/` 全过。
- `bun patch.js --check` 在当前源码树上的输出与改前逐字一致。
