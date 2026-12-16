# 1205 差链路同步：按版本预取与分批取包

目标包: script
目标文件: ./script/lib/syncPlan.js, ./script/lib/syncRun.js, ./script/chromiumBump.js, ./script/chromiumSync.test.js, ./script/chromiumBump.test.js, ./i18n/zh/README.md
前置依赖: 1201

## 一、闭环目标

`gclient sync` 对每个子仓 `git fetch --prune origin` 拉全部分支头，再 checkout。一条 80–120 秒必断、持续吞吐 60–80KB/s 的国际链路上，这种长传输永远到不了头：2026-12-16 把树从 `161.0.8207.0` 换到 `160.0.8195.35`，`chromiumBump.js --sync` 连续 5 次失败，卡在 vpython 环境、GitHub 握手、子仓整包、clang 与 CIPD 五个不同的地方；靠临时的预取脚本才走完。把这些做法收进同步脚本，下一次换 tag 不用再手工救火。

## 二、核心设计与规范要求

1. gclient 只在本地没有钉住的版本时才 fetch（`gclient_scm.py` 的 `update`：「Fetch upstream if we don't already have |revision|」）。同步前先按 DEPS 逐仓把版本取到本地：解析 DEPS（`Var()`、`{var}` 两种写法都要展开），跟着 `recursedeps` 进子 DEPS（angle、dawn、openscreen、devtools-frontend、webpagereplay），子 DEPS 里不以 `src/` 开头的名字相对它自己的目录。
2. 每个本地已有的 git 依赖缺版本时取 `git fetch --depth=1 --negotiation-include=HEAD <url> <sha>`。gclient 建的子仓是没有任何 ref 的浅克隆，不报 have 服务端就发整棵树（libc++ 约 12MB）；把 HEAD 报成 have 才只发两版之间的差量（同一个仓 22 个对象、20 秒）。需要带 `--negotiation-include` 的 git（本机 2.56）。不碰子仓的 origin：改了上游地址 gclient 会再整仓取一遍。
3. 整包仍传不完的仓（实测 v8）：先 `--filter=blob:none` 取提交和目录树，`git rev-list --objects --missing=print <sha> --not HEAD` 列出缺的 blob，64 个一批走 `git -c fetch.negotiationAlgorithm=noop fetch <promisor> --no-tags --no-write-fetch-head --recurse-submodules=no --filter=blob:none --stdin`，stdin 每行是一个 refspec，写裸对象号（不是 `want <oid>`）；一批失败就对半拆。promisor remote 的四个配置项（`remote.<名>.url`、`.promisor`、`.partialclonefilter`、`extensions.partialClone`）只在取包期间存在，取完即删；期间所有 git 调用带 `GIT_NO_LAZY_FETCH=1`，否则 `git cat-file -e <sha>` 会触发整段历史的惰性取包。
4. 走网络的 git 调用统一带 `http.lowSpeedLimit=2000`、`http.lowSpeedTime=45`（链路挂死时 45 秒放弃，而不是无限等）与 `http.version=HTTP/1.1`（代理上 HTTP/2 的 framing 错误），代理与直连交替重试。代理只从环境变量读，不写任何 git 配置。
5. GCS 对象（clang 在 git 检出里就是两个：主包与 llvmobjdump）：gclient 用 `gsutil cp` 整文件下载，不可续传。按 DEPS 的 `sha256sum` 与 `size_bytes` 续传下载到本地后，调 gclient 自己的 `GcsDependency.DownloadGoogleStorage()` 做校验、解包和标记文件，只把 `Gsutil.check_call('cp')` 换成本地拷贝；标记齐了 gclient 就跳过。
6. CIPD 包不是 web0 的构建输入时可以后补：`gclient sync` 支持 `--ignore-dep-type cipd`。`chromiumBump.js --sync` 加 `--skip-cipd` 透传给这一步，收尾的 `git clean`、`runhooks`、bootstrap、软链、钉版本照常；日志里列出被跳过的包，留给下一次正常同步。
7. `runhooks` 里 vpython 的 uv 下载默认全并发，差链路上会超时：同步命令自己带 `UV_CONCURRENT_DOWNLOADS=2`、`UV_HTTP_TIMEOUT=300`。

## 三、测试

- DEPS 解析的夹具：`Var()`、`{var}`、带条件的 `gcs` 条目、`recursedeps` 的相对名，各给一份最小 DEPS 文本。
- `syncPlan.js` 的步骤表：带 `--skip-cipd` 时 `gclient sync` 的命令行，收尾步骤的顺序不变。
- `syncRun.js` 的干跑输出：预取、GCS、各步骤的命令逐条印出，不碰树。
- 预取的每条 git 命令行是纯函数的输出，单测逐字比对；不在测试里碰网络。

## 四、相对参考路径

- ./script/lib/syncPlan.js
- ./script/lib/syncRun.js
- ./script/chromiumBump.js
- ./script/chromiumSync.test.js
- ./engine/src/third_party/depot_tools/gclient_scm.py
- ./engine/src/third_party/depot_tools/gclient.py

## 五、验收标准与执行命令

- `./test.sh` 全过。
- `bun script/chromiumBump.js --sync --tag <ver> --dry-run` 打印预取清单与每一步的命令。
- 分类 A（本机可做）：干跑与单测。实测留给下一次换 tag：链路差时按日志里的预取清单逐仓确认，`gclient sync` 阶段不再出现 `git fetch --prune`。
