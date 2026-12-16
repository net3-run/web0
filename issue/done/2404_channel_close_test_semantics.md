# 2404 修复 v8_test 既有失败：ChannelClosedAfterContextClose 文案与状态机对齐

目标包: embed
目标文件: ./embed/plugin/v8_test.cc（失败用例所在；若裁定实现侧错，则连同对应语义代码）
前置依赖: 2401

## 一、闭环目标

`web0:web0_plugin_v8_test` 的 `ChannelClosedAfterContextClose` 在 dev 上是既有失败（2026-12-13 由 2002 开发代理 stash 后在干净 dev 上重建复验确认，非在途改动引入；`./test.sh` 只跑 bun 与 cargo，覆盖不到 C++ ninja 测试目标，故长期漏网）：期望文案与实际不符——测试要 "the channel is closed"，实际得 "the resource is closed"。上下文关闭后对已关通道的 ask 应该是哪条语义，以 1706/2401 的状态机为准裁定：哪侧错了改哪侧，测试与实现重新对齐后全绿。

## 二、核心设计与规范要求

1. 先读 1706（delivery merge）与 2401（分片通道注册表）的状态机：上下文关闭时通道进入什么状态、该状态下的 ask 应抛什么文案。实现语义对、测试期望漂移 → 改测试期望，并在用例注释里写明状态依据；实现文案或状态错 → 改实现。不放宽断言来「修」测试：文案断言钉在状态机语义上，不做 `contains` 一类弱化。
2. 顺带核对同族文案断言有没有同样的漂移：grep `is closed` 在 v8_test.cc 与 plugin_host_test.cc 的断言处，一次修齐，不留第二处。

## 三、测试

- `engine/src/third_party/ninja/ninja -C engine/out/161.0.8207.0-aarch64-apple-darwin-9b9d4e316b28 web0:web0_plugin_v8_test` 全绿（35/35）。
- `./test.sh` 全绿；`./sh/clippy.sh` 0。

## 四、相对参考路径

- issue/done/1706_delivery_merge.md
- issue/done/2401_callback_and_async_sharded_zero_queue.md
- embed/plugin/delivery.h
- embed/plugin/delivery.cc
- embed/plugin/v8_test.cc

## 五、验收标准与执行命令

- `web0:web0_plugin_v8_test` 35/35 通过；grep 确认同族文案断言无第二处漂移。
- 执行 `./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

- 分类 A（本机增量构建可验）：失败已复现在干净 dev 上，构建键 161.0.8207.0-aarch64-apple-darwin-9b9d4e316b28 的 `web0:web0_plugin_v8_test` 一条命令即可闭环。
- 来源：2002 开发代理跑 `web0_plugin_v8_test` 时发现（34/35），stash 复验排除在途改动；`ChannelClosedAfterContextClose` 期望 "the channel is closed"，实际 "the resource is closed"。该 C++ 目标不在 `./test.sh` 覆盖内，属测试盲区发现的存量缺陷。
- 卡是防回归的最小闭环：先裁定语义侧（读 1706/2401），再改错的一侧；禁弱化断言。
- **审查补记（2026-12-13，收口定案）**：裁定为测试期望漂移，实现对：2401 `ChannelTable::Close` 置 `closed`（callback.cc:183）→ 0308 答 `WEB0_PL_ERR_CLOSED`（callback.cc:150/162/172）→ 无 detail 时默认文案 "the resource is closed"（status.h:50），SDK 侧 error.rs:221/278 刻意镜像同一文案，两侧统一是设计意图；"the channel is closed" 全仓不存在。只改用例期望（`EXPECT_EQ` 精确匹配未弱化），注释写明状态依据；同族 `is closed` 断言逐一核对无第二处漂移。验收口径修正为「目标全绿 0 失败」：用例数随 2002 的用例改造变化（HEAD 26 → 两卡合入后 34），卡面原写 35/35 是甄别期单一快照，不再钉数字。
