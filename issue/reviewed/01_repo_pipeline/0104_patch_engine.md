# 0104 特征自动打补丁引擎 patch.js

目标包: patch
目标文件: ./patch.js, ./patch/lib/ruleApply.js, ./patch/lib/ruleRegistry.js, ./patch/patch.test.js
前置依赖: 无

## 一、闭环目标

建成按源码特征锚点打补丁的引擎 `patch.js`，支持 `--apply`、`--check`、`--revert`。它取代行号 diff：Chrome 升级后锚点漂移时，第一条出错信息就指出规则、文件与上下文。引擎只负责把规则套到文件上，具体的补丁规则由后续卡片逐个加入。

## 二、核心设计与规范要求

1. 规则是纯数据，每个补丁模块导出 `rule_li`。一条规则的字段：
   - `id`：全局唯一，`snake_case`。
   - `file`：相对源码根的路径，不得越出源码根。
   - `anchor`：字面字符串或正则，不含行号。正则不必带 `g` 标志，多行块用 `[\s\S]` 或逐行重复的正则一次命中。
   - `expect`：锚点期望命中次数，默认 `1`。
   - `op` 与载荷。`op` 取 `patch/lib/ruleApply.js` 导出的数值常量，不用字符串：
     - `OP_REPLACE` 加 `with`：把命中片段整体替换。
     - `OP_INSERT_BEFORE` / `OP_INSERT_AFTER` 加 `with`：在命中片段前或后插入，命中片段保留。
     - `OP_WRAP_GUARD` 加 `guard`：把命中点所在的整行包进条件编译，锚点可以只是行内片段。`.gn` / `.gni` 用 `if (guard) {` 与 `}`，块内缩进两格；其余扩展名按 C++ 用 `#if guard` 与 `#endif`，沿用首行缩进。
     - `OP_REMOVE`：删除命中片段，用于删列表元素或连续行块。
     - `OP_ADD` 加 `from`：把 `embed/patch/<from>` 复制成 `file`，`from` 省略时与 `file` 同路径。
     - `OP_REMOVE_FILE`：删除整个文件。
2. `patch/lib/ruleRegistry.js` 的 `MODULE_LI` 按先后顺序登记补丁模块，后续卡片往里追加；`--module <file>` 临时加载未登记的模块，新模块先单独验证再登记。加载时校验每条规则：`id` 合法且不重复，`op` 已知，载荷齐全，`file` 与 `from` 不越界，`OP_ADD` 是所在文件的第一条规则（新增文件的基础内容只能归一条规则所有）。
3. 状态记在 `engine/patch_state.json`，内容是 `{ tag, rule_map }`。`rule_map` 按规则 `id` 记 `{ file, before, after }`：打补丁前后文件的 SHA-256，新增文件 `before` 为 `null`，删除的文件 `after` 为 `null`，`--revert` 据此决定删除还是 `git checkout`。源码里不留标记注释，格式化器会把它清掉，各语言注释语法也不统一。
4. 每条规则三态：未打、已打、漂移。判定顺序：
   - 已打：文件指纹等于记录的打补丁后指纹。
   - 未打：文件指纹等于记录的打补丁前指纹，且锚点命中数正确。这是同一版本重新同步后的树，锚点旁边恰好相似的行不参与判定。
   - 其余情形先找补丁痕迹：`replace` 的锚点消失而 `with` 在文件里，`insertBefore` / `insertAfter` 的每个命中点旁边已有 `with`，`wrapGuard` 的每个命中点前后已有条件编译行，都算已打；命中点在末行且后面没有换行时不算，因为后面不可能有收尾行。这几个 `op` 打完后锚点仍在，只数命中次数会二次打补丁。
   - `remove` 不留痕迹，改由 git 判定：文件相对 HEAD 有改动说明树上有补丁，锚点消失即已打；文件干净而锚点不在，是上游挪走了目标，报漂移。Chromium 的每个 DEPS 仓库是独立 git 仓，所以 git 在文件所在目录运行。
   - 没有痕迹且锚点恰好命中 `expect` 次，为未打；只有部分命中点带痕迹，为漂移。
5. `--check` 要求整棵树全未打或全已打；出现漂移或混合状态时逐条打印 `id`、文件、锚点、原因、每个命中点前后各 `3` 行上下文，并以数值错误码退出。
6. `--apply` 只处理未打的规则：先在内存里对全部文件依次套用并校验，任何一条漂移就整体放弃；全部通过才写盘并更新状态文件。没有未打的规则时零写入，连状态文件也不碰。
7. 同一文件上的多条规则链式判定：后面的规则在前面的规则打完之后的内存文本上定位，所以它的锚点可以是前面的规则写入的文本。`OP_ADD` 新建的文件同样可以被后面的规则修改。
8. `--revert` 按状态文件记录的路径 `git checkout`，`OP_ADD` 来的文件直接删除，然后删除状态文件。
9. `OP_REMOVE_FILE` 默认拒绝 `*.gn`、`*.gni`、`*.grd`、`*.grdp`、`*.isolate`、`*.pydeps`，误删构建文件会直接断构建；确需删除时规则显式写 `force: true`。
10. `OP_ADD` 的判定分四步：目标文件不存在为未打；等于模板为已打；记录显示模板在本规则写出之后变过，为未打，重新覆盖并让同文件后面的规则在新模板上再跑一遍；其余情况由同文件后面的规则定，有后续规则处于已打状态说明文件是本规则建出来的，判已打，否则是来源不明的文件，报漂移，不覆盖。
11. 退出码：`2` 规则不合法，`3` 漂移，`4` 未打与已打混合（仅 `--check`），`5` 文件或 git 命令失败。
12. 补丁常驻：补丁只把上游硬编码改成受 `web0_*` 参数控制，特性开关只改 `args.gn`，不按特性选择性打补丁。
13. 严格遵守 `./skill/js.md`：纯函数、无 `class`、合并 `const`、`import.meta.dirname`、`@1-/read` / `@3-/write`、数值错误码与数值状态常量。

## 三、测试

- `patch/patch.test.js` 用临时夹具目录覆盖：
   - 精确命中并应用，记录的指纹首尾相接；把文件与状态文件设为只读后再次 `--apply` 仍成功，证明零写入。
   - 锚点缺失与命中次数不符的漂移报告，逐行比对输出，含上下文与命中标记。
   - 七种 `op` 各一例；`wrapGuard` 的 C++ 与 GN 两种语法，含行内片段锚点与带缩进的类成员。
   - 同一文件多条规则的叠加，后面的规则以前面的输出为锚点。
   - 中途漂移时整体不写盘。
   - `--revert` 还原修改与新增文件；`OP_REMOVE_FILE` 对构建文件的拒绝与 `force: true`。
   - 升级后的判定：补丁随树带过来而状态文件丢失，靠痕迹判为已打；新源码上锚点都在，判为未打；干净的文件上锚点消失，判为漂移；部分命中点带痕迹，判为漂移。
   - 未打与已打混合时 `--check` 报错、`--apply` 补齐；`OP_ADD` 跟随模板更新并拒收来源不明的文件；`OP_ADD` 的文件被后续规则编辑后重跑仍判已打，模板变过则连同后续规则一起重打，模块后来新增的规则由 `--apply` 补齐。
   - 命令行：已登记模块的规则数、`--module` 追加其上、漂移退出码、规则不合法退出码、未知选项。
   - 第一个登记的模块 `patch/rule/buildMount.js`：根构建文件摘录上的逐条效果，应用、核对与还原；已同步的源码树上每个锚点恰好命中一次，或者全部已打。

## 四、相对参考路径

- `../git/crwebview/patches/003.android_webview.BUILD.gn.patch:1`
- `../git/thorium/patch_scripts/series/apply_series.py:117`
- `../git/thorium/patch_scripts/series/apply_series.py:251`
- `../git/ungoogled-chromium/utils/prune_binaries.py:208`
- `../git/ungoogled-chromium/utils/domain_substitution.py:119`

## 五、验收标准与执行命令

- `bun test patch/` 全绿。
- `bun patch.js --check --root ./engine/src` 在未打补丁的源码树上返回 `0`，登记的第一个模块 `patch/rule/buildMount.js` 报 14 条未打（2026-12-08 实测）。
