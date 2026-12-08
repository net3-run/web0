# 1201 Chrome 自动升级与漂移检测脚本

目标包: script
目标文件: ./script/chromiumBump.js, ./script/chromiumBump.test.js, ./patch.js, ./patch/lib/patchCheck.js, ./patch/lib/drift.js, ./tool/featureMatrixCheck.js, ./tool/lib/featureCheck.js
前置依赖: 0103, 0104, 0605, 0701

## 一、闭环目标

实现自动追踪最新 Chromium Stable 版本的升级工具 `script/chromiumBump.js`：钉 `refs/tags/<ver>` 拉取新版本 → 按 0103 的五步同步 → 全量跑 `bun patch.js --check` 检测锚点漂移 → 输出漂移定位报告并自动触发三档预设试编，使跟踪最新版 Chrome 常态化。

## 二、核心设计与规范要求

1. 查询 Chromium 官方发布通道获取最新 Stable 版本号，与 `engine/chromium.ver` 比对；版本一律钉 `refs/tags/<ver>`——同一版本号对应多个提交，`chrome/VERSION` 内容相等的 commit 与发行 tag 可能错位（发行 tag 是轻量 tag）。
2. 同步流程复用 0103 的五步，前四步 thorium 已验证：按 tag 浅取并 checkout（`fetch_revision`，`chromium_sync.py:174`）；`gclient sync --no-history --force --reset --nohooks`（`sync_command`，`chromium_sync.py:465`）；`git clean -ffd`；`gclient runhooks`（`chromium_sync.py:401`）；最后跑树内 depot_tools 的 `ensure_bootstrap`，它只下载缺的引导程序、不动检出。
3. 在 AtomGit fork 子仓创建升级分支并同步源码与 DEPS，随后执行全量 `patch/rule/*.js` 的 `--check`；`engine/patch_state.json` 的前后指纹随升级重算，判定仍以锚点 `expect` 为准。
4. 如发现任何锚点缺失或数量变化，生成结构化 Markdown 漂移清单（精确指出模块 js、目标文件、期望锚点与相邻上下文），阻断自动合并并发出告警；全部通过则依次试编三个预设 `preset-minimal`、`preset-standard`、`preset-full` 与默认构建（`preset-full,jit`），入口是 `bun script/build.js --features <列表>`，编出的 `web0` 跑页面加载冒烟回归。
5. 严格遵守 `./skill/js.md`。
6. 漂移给候选，不只给零：`bun patch.js --check` 遇到锚点命中数不对时，`patch/lib/drift.js` 在同一文件里按行做相似度匹配，报出最接近的几行与相似度，修规则的人一眼看到上游把哪一行改成了什么。
7. 只读相关的上游改动：`bun patch.js --upstream-diff <旧 tag>` 列出被补丁的那些文件在两个 tag 之间的 `git diff`（源码树是带 tag 的 git 检出），其余成千上万个文件的改动与我们无关。升级时先看它，再改规则。
8. 参数生效核对：`bun tool/featureMatrixCheck.js` 多查一步，每个带 `arg_li` 的特性至少被源码树里一个 `BUILD.gn` 或 `.gni` 读取，读不到的在总纲的矩阵里标成「设了白设」；`web0_*` 只进了 buildflag 头、没有任何文件读它的，同样标出来。这一步要源码树在，没有时跳过并说明。

## 三、测试

- 用模拟升级夹具测试无漂移自动前进与故意破坏某上游锚点时的精准漂移定位报告。
- 夹具验证 tag 格式与 `refs/tags/` 前缀拼装、五步命令序列。
- 漂移夹具：锚点被上游改掉一行，报告里有候选行与相似度，候选正是改后的那一行。
- 参数生效：夹具里一个参数被某个 `.gni` 读取、另一个没有，报告只点名后者。

## 四、相对参考路径

- `./engine/src/chrome/VERSION:1`
- `../git/thorium/chromium_sync.py:174`
- `../git/thorium/chromium_sync.py:401`
- `../git/thorium/chromium_sync.py:465`

## 五、验收标准与执行命令

- `./test.sh` 全绿；`bun script/chromiumBump.js --check-only` 可正常产出版本比对与补丁检查报告。
- 无漂移的升级分支上 `bun script/build.js --features preset-minimal` 编出 `web0` 且冒烟回归通过，其余两档预设与默认构建同路径验证。
