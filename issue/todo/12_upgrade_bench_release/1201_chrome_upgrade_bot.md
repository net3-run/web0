# 1201 Chrome 自动升级与漂移检测脚本

目标包: script
目标文件: ./script/chromiumBump.js, ./script/chromiumBump.test.js
前置依赖: 0103, 0104, 0605, 0701

## 一、闭环目标

实现自动追踪最新 Chromium Stable 版本的升级工具 `script/chromiumBump.js`：钉 `refs/tags/<ver>` 拉取新版本 → 按 0103 的五步同步 → 全量跑 `bun patch.js --check` 检测锚点漂移 → 输出漂移定位报告并自动触发三档预设试编，使跟踪最新版 Chrome 常态化。

## 二、核心设计与规范要求

1. 查询 Chromium 官方发布通道获取最新 Stable 版本号，与 `engine/chromium.ver` 比对；版本一律钉 `refs/tags/<ver>`——同一版本号对应多个提交，`chrome/VERSION` 内容相等的 commit 与发行 tag 可能错位（发行 tag 是轻量 tag）。
2. 同步流程复用 0103 的五步，前四步 thorium 已验证：按 tag 浅取并 checkout（`fetch_revision`，`chromium_sync.py:174`）；`gclient sync --no-history --force --reset --nohooks`（`sync_command`，`chromium_sync.py:465`）；`git clean -ffd`；`gclient runhooks`（`chromium_sync.py:401`）；最后跑树内 depot_tools 的 `ensure_bootstrap`，它只下载缺的引导程序、不动检出。
3. 在 AtomGit fork 子仓创建升级分支并同步源码与 DEPS，随后执行全量 `patch/*.js` 的 `--check`；`engine/patch_state.json` 的前后指纹随升级重算，判定仍以锚点 `expect` 为准。
4. 如发现任何锚点缺失或数量变化，生成结构化 Markdown 漂移清单（精确指出模块 js、目标文件、期望锚点与相邻上下文），阻断自动合并并发出告警；全部通过则依次试编三个预设 `preset-minimal`、`preset-standard`、`preset-full` 与默认构建（`preset-full,jit`），入口是 `bun script/build.js --features <列表>`，编出的 `blink_client` 跑页面加载冒烟回归。
5. 严格遵守 `./skill/js.md`。

## 三、测试

- 用模拟升级夹具测试无漂移自动前进与故意破坏某上游锚点时的精准漂移定位报告。
- 夹具验证 tag 格式与 `refs/tags/` 前缀拼装、五步命令序列。

## 四、相对参考路径

- `./engine/src/chrome/VERSION:1`
- `../git/thorium/chromium_sync.py:174`
- `../git/thorium/chromium_sync.py:401`
- `../git/thorium/chromium_sync.py:465`

## 五、验收标准与执行命令

- `bun test script/` 全绿；`bun script/chromiumBump.js --check-only` 可正常产出版本比对与补丁检查报告。
- 无漂移的升级分支上 `bun script/build.js --features preset-minimal` 编出 `blink_client` 且冒烟回归通过，其余两档预设与默认构建同路径验证。
