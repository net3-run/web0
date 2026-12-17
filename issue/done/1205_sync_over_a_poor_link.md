# 1205 差链路同步：按版本预取与分批取包

目标包: script
目标文件: ./script/lib/syncPlan.js, ./script/lib/syncRun.js, ./script/lib/syncDeps.js, ./script/lib/syncFetch.js, ./script/lib/syncGcs.py, ./script/chromiumBump.js, ./script/chromiumSync.test.js, ./script/chromiumBump.test.js, ./i18n/zh/README.md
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

### 实现记录（2026-12-17）

#### 设计与模块

- 新增 `script/lib/syncDeps.js`：DEPS 文本的解析与预取命令的纯函数。`depsParse(text, name, parent_eff)` 只收下 DEPS 用到的 Python（赋值、字典/列表/元组、隐式字符串拼接含括号包裹、`+` 链、数字/布尔/None、注释、`Var()`/`Str()`），其余一律报错；`{}`、`{0}`、`{a.b}`、不配对的 `{` 这类 `str.format` 过不去的写法也报错；`gitLi`/`gcsLi`/`cipdLi` 按仓归位（`src/` 之外的名字相对 DEPS 自己的目录，没写 `use_relative_paths` 而名字又不在 `src/` 下时解析报错；写了该标志则一律盲 join，`src/` 开头的名字照 gclient 的 `_postprocess_deps` 落回 DEPS 自己的目录，angle 的 `src/tests/restricted_traces/…` 因此归位到 `third_party/angle/src/tests/…`）；`gitLi` 的行带 condition，非 40 位 sha 的钉版打印 `<rel>: pinned to <rev>, gclient brings it` 后留给 gclient；命令生成器 `plainFetchCmd`、`promisorSetLi`/`promisorRmLi`、`treesFetchCmd`、`missingBlobCmd`、`blobsFetchCmd`、`blobBatchLi`、`gcsUrl`、`curlCmd`，全部带 `http.lowSpeedLimit=2000`、`http.lowSpeedTime=45`、`http.version=HTTP/1.1`。
- 新增 `script/lib/syncFetch.js`：预取的执行。`prefetchRun(src_dir, engine_dir, is_dry, is_skip_cipd, run = netRun)` 按 DEPS 逐层走（子 DEPS 用 `git show <rev>:DEPS`，带 `GIT_NO_LAZY_FETCH=1`），每层解析完先问一次条件（`rowsInCondition` → Python 的 `cond` 模式，目标平台取 `engine/.gclient`，不再由参数传），条件为假的行印 `<rel>: out of its condition, gclient leaves it`，不取也不递归；缺版本先浅取（2 次），不行走分批（`--filter=blob:none` 取树，缺的 blob 64 个一批，`pull` 失败对半拆，promisor 四项配置取完即删，全程 `GIT_NO_LAZY_FETCH=1`）；`gcsEnsure` 把各层的 rows 从 stdin 喂给 Python 的 `plan` 模式（stdout 收回计划，全程只在内存），缺的对象 `curl -C -` 续传（30 次上限），再把计划从 stdin 喂给 `install` 模式，由 gclient 自己的 `DownloadGoogleStorage()` 校验、解包、写标记，install 捕获输出、失败时打出并取末行进错误元组；`netEnv` 代理与直连按奇偶交替，代理只读环境变量。
- 新增 `script/lib/syncGcs.py`：二.5 选了独立 `.py`，三个模式都走 stdin/stdout，不落任何中间文件。`plan` 与 `cond` 的变量表不做手抄：构造 `gclient.GClient.LoadCurrentConfig` 读 `engine/.gclient`（不在时用 `GClient.__init__` 的默认值），内建变量取 `get_builtin_vars()`（默认目标 CPU 即主机架构，本机 `checkout_arm64` 为真），`custom_vars`（`checkout_configuration`）从 solution 取，再按 gclient 的变量序（自己的 vars < 内建 < custom_vars）叠在 DEPS 的 vars 上，用 `gclient_eval.EvaluateCondition` 求条件：plan 算出本机缺的 GCS 对象与被跳过的 CIPD 包，cond 对一层的 git 条件回布尔数组；`install` 把 `Gsutil.check_call('cp')` 换成下载目录的本地拷贝，`stat` 按对象是否解包回答可执行位（tar 与 zip 都解包，单文件产物如 clang-format 回 `executable: 1`，与 `set_executable_bit` 的读取方式一致），校验、解包、标记文件全是 gclient 的代码。解释器优先树内 `depot_tools/python-bin/python3`（venv，`-BsE`），否则 PATH 上的 `python3`。
- `syncPlan.js`：`stepLi(tag, is_hook, remote, skip_cipd)` 在 `--skip-cipd` 时给 gclient sync 加 `--ignore-dep-type cipd`，五步顺序不变。
- `syncRun.js`：新增 `OPT_SKIP_CIPD`、`ERR_DEPS`；`syncEnv()` 给每一步带 `UV_CONCURRENT_DOWNLOADS=2`、`UV_HTTP_TIMEOUT=300` 与 `GIT_CONFIG_COUNT` 三项 http 设置；预取插在第一步（tag 取出并核对之后）与第二步之间，干跑时在同样的位置打印计划。
- `chromiumBump.js`：新增 `--skip-cipd` 与 `--dry-run`，透传给 `syncRun`，收尾（clean、runhooks、bootstrap、软链、钉版本）不变。`chromiumSync.js` 不在卡片目标文件里，没动它；`OPT_SKIP_CIPD` 已在 `syncRun` 备好，要挂是三行的事。

#### 关键发现：DEPS 变量按 gclient 的真实次序解析

gclient 解析子 DEPS 用的是 `gclient_eval.Parse(deps_content, filepath, self.get_vars(), ...)`，而 `get_vars()` 的序是「自己的 vars < 父链 < 内建 < custom_vars」——父级覆盖子文件。第一版实现按子优先合并时，干跑把 angle 自带的 clang、devtools 的 chrome-for-testing（共 328 MB）都算成了待下载；真实树里这些目录不存在，gclient 在 chromium 树里从不取它们（devtools/angle 的 `build_with_chromium` 被根的 `True` 压住）。改成父级优先后，GCS 计划收敛为「every object for mac is in place」。同一次核对还修了括号包裹的隐式拼接条件（webpagereplay 用 `('a and ' 'b')`），此前被当成元组丢掉了条件。

#### 干跑样例

`bun script/chromiumBump.js --sync --tag 160.0.8195.35 --dry-run --skip-cipd`（树在 160.0.8195.35）：

```text
# every step runs with UV_CONCURRENT_DOWNLOADS=2 UV_HTTP_TIMEOUT=300
# and git http.lowSpeedLimit=2000 http.lowSpeedTime=45 http.version=HTTP/1.1
[1/5] fetch the tag
(src) $ git fetch --depth=1 --force origin +refs/tags/160.0.8195.35:refs/tags/160.0.8195.35
(src) $ git checkout --detach --force refs/tags/160.0.8195.35

== prefetch ==
chrome/browser/resources/preinstalled_web_apps/internal: out of its condition, gclient leaves it
third_party/clang-format/script: 65b9a76fae is here
third_party/openscreen/src/build: out of its condition, gclient leaves it
third_party/dawn/third_party/directx-headers/src: 980971e835 is here
third_party/dawn/third_party/webgpu-cts: 1d8c6b1faf is here
third_party/dawn/third_party/abseil-cpp: out of its condition, gclient leaves it
cipd skipped: buildtools/mac, chrome/test/data/safe_browsing/dmg, components/variations/test_data/cipd, …（本机 35 个，含 updater、enterprise_companion、goldctl）
gcs: every object for this host is in place
[2/5] gclient sync
(.) $ gclient sync --no-history --force --reset --nohooks --delete_unversioned_trees --ignore-dep-type cipd
[3/5] git clean
[4/5] gclient runhooks
[5/5] bootstrap depot_tools
(src/third_party/depot_tools) $ ./ensure_bootstrap
```

条件为假的 git 依赖整层先被筛掉（本次干跑 311 行），不再进预取；dawn 的 `directx-headers`、`webgpu-cts` 保留，dawn 与 angle 的 `abseil-cpp` 丢弃，与 gclient 的回答逐行一致。缺版本的仓会先印浅取命令，再印分批的整套：`<rel>: missing f5349d9e61`、`(rel) $ git -c http.lowSpeedLimit=2000 … fetch --no-tags --depth=1 --negotiation-include=HEAD <url> <rev>`、promisor 四条 `git config`、取树一条、`--stdin` 一条（64 个裸对象号一行一个，失败对半拆）、四条 `--unset-all`。GCS 缺对象时印 `gcs: N objects short, X bytes`、每对象一条 `curl -sS -L -C - --speed-limit 2000 --speed-time 45 -m 1800 -o …` 与一条 `python3 -BsE syncGcs.py install`（计划从 stdin 进）。

#### 测试

- 夹具（`script/chromiumSync.test.js`）：`DEPS_FIXTURE`（`Var()` 拼 url、`{var}` 在名字与 url、`Str()` 的值、括号内拼接的 gcs 条件（webpagereplay 场景的回归）、recursedeps 元组形式、带条件的 git 依赖、非 sha 钉版、`${{platform}}` 的 cipd 包）；`PARENT_FIXTURE` + `CHILD_FIXTURE`（相对名落回 DEPS 自己的目录、父级 var 压过子文件的同名 var、子文件带 `use_relative_paths`）。解析报错分支：不支持的调用（含 `Condition`）、未定义的 `Var` 与 `{var}`、`Str` 多参、字典重复键、顶层重复赋值、recursedeps 指向别的 DEPS 文件名、缺 `use_relative_paths` 的 `src/` 外名字。
- 命令逐字比对：浅取、promisor 置/删、取树、列缺 blob、`--stdin` 批取（`fetch.negotiationAlgorithm=noop` 在最前）、curl、GCS 的 plan/cond/install 参数（stdin/stdout，无中间文件）；`blobBatchLi` 64 个一批；`pull` 用注入的假 runner 验证「4 个一批失败 → 对半拆成 2+2，stdin 全是裸对象号」；`netEnv` 验证奇偶交替、`GIT_NO_LAZY_FETCH=1`、直连时代理键全删。
- 条件过滤：临时树三行——无条件行（仓里已提交钉版，走到 `is here`）、真条件行（不检出，走到 `not checked out`）、假条件行（检出存在，只印 `out of its condition`）；注入的假 runner 全程零调用。
- 真实树回归：按 walk 的顺序对六份真实 DEPS 的每一层，用 depot_tools 自己的 `gclient_eval.Exec`（父层 vars 作 `vars_override`，内建变量按 `GClient.get_builtin_vars()` 口径）逐行求条件，断言与 `rowsInCondition` 的结果逐行一致；dawn 的 `directx-headers`、`webgpu-cts` 保留，dawn 的 `abseil-cpp` 丢弃；树或 depot_tools 不在时跳过。
- GCS 可执行位回归（离线）：把 `engine/src/third_party/clang-format/script/clang-format-diff.py` 当作已下载对象放进临时下载目录，对临时 engine（`src/third_party/depot_tools` 软链到真实树）跑 `install` 模式，断言落盘的 `clang-format` 可执行且 sha256 一致；树内 depot_tools 不在时跳过。
- `syncPlan` 步骤表：`--skip-cipd` 只改 gclient sync 一行，五步顺序不变。
- 干跑：`chromiumSync.js --dry-run` 对真实树打全计划（含预取节与环境变量说明），不碰树，且把 `TMPDIR` 指到空目录后目录仍是空的；`chromiumBump.js` 的 `--skip-cipd --dry-run` 透传且不写 `chromium.ver`。
- Python 门禁：spawn `python3 -c 'compile(...)'` 校验 `syncGcs.py`（不写 pyc），没有 `python3` 时直接失败并说明。
- DEPS 解析另对真实树的六份 DEPS（根 + angle/dawn/openscreen/devtools/webpagereplay）跑通过，git/cipd/recursedeps 计数与一份 Python ast 参考实现逐项一致（gcs 侧我按对象计数，参考按条目计数，比例一致）。

#### 门禁与没碰树的证据

- `bun test --path-ignore-patterns='engine/**' script/`：123 pass / 0 fail，退出码 0（含真实树回归测试，本机真跑）。
- `bun tool/issueRefCheck.js`：1423 in 170 files, bad 0，退出码 0。
- `bun tool/featureMatrixCheck.js`：errors 0，退出码 0。
- `bun tool/issuePlanCheck.js`：167 cards in 25 phases, errors 0，退出码 0。
- 两个干跑退出码均 0。干跑前后各取一次快照，逐项一致：`git -C engine/src rev-parse HEAD` = `a0dd112bd0c97c7a7e6a330c33856bd93c33c089`，`engine/chromium.ver` = `160.0.8195.35`，`git status --short` 的改动清单（另一代理的 BUILD.gn 等）逐行相同。干跑对树只做只读查询（`git cat-file -e`、`git rev-list --missing=print`、`git show`，均带 `GIT_NO_LAZY_FETCH=1`），计划只在内存，磁盘上不落任何新文件。
- 归档前复跑：完整 `bun test --path-ignore-patterns='engine/**'` 169 pass / 0 fail；两个干跑退出 0，源码树快照一致，系统临时目录没有被创建（改版前旧代码留下的 `web0-gcs/plan.json`、`rows.json` 已删）。下载目录 `web0-gcs/` 只由真实下载创建，跨次运行保留以支持续传，满时可手动清。
- 对改过的文件跑了 `bun fmt`，`bun fmt --check` 通过。
- `chromiumSync.js --dry-run` 耗时：改版后 5 次 4.8–8.8 秒（复审时 6.6 秒）。第 2 条让 plan/cond 的每次 Python spawn 从只导 `gclient_eval` 变为导整个 `gclient`：venv python 每次 +0.4 秒（0.06 → 0.46），一次干跑 7 次 spawn 约 +2.8 秒；换来的内建变量表与 gclient 完全同源，值得保留。

#### 甄别结论（2026-12-17）

- DEPS 解析收窄为子集：采纳。收窄的方向只有一条——gclient 会报错的写法这里也报错。gclient 只认 `Str` 与 `Var` 两种调用，字典重复键与顶层覆盖变量都报错，解析器照此对齐（`Condition()` 的支持因此删掉）；`recursedeps` 指向别的文件名、`src/` 外的名字缺 `use_relative_paths`、`str.format` 过不去的写法，都中止而不是猜。现行七份 DEPS（根、v8、angle、dawn、openscreen、devtools、webpagereplay）全部通过。
- 条件过滤与 GCS 计划依赖树内的 depot_tools：采纳。它不在时不过滤、不算 GCS 计划，各打一行说明，行为回到「预取全部、GCS 交给 gclient」。内建变量不手抄，取 `GClient.get_builtin_vars()`：gclient 的默认目标 CPU 是主机架构（`gclient.py` 的 `_enforced_cpu`），手抄的那版把它写死成假。
- 预取串行：采纳。差链路上瓶颈是带宽，并发没有收益；下一次换 tag 实测嫌慢再加。
- 两轮只读审查抓到、已修的三处：`syncGcs.py` 的 `stat` 桩回空输出会让单文件产物（`clang-format`）装成不可执行且标记照写、永不自愈；`rowsInCondition` 的 `keep[idx]` 下标错位，真实树上错丢 dawn 的 `directx-headers` 与 `webgpu-cts`（根层条件恰好全假，错位被掩盖）；`--dry-run` 曾往系统临时目录写两个文件，与文档「不动任何文件」不符，改走 stdin/stdout。真实树回归测试由第一条与第二条而来。
- `syncGcs.py` 是仓库里第一个 Python 文件。用 Python 的理由是只复用 gclient 自己的代码（`GcsDependency.DownloadGoogleStorage`、`EvaluateCondition`、`get_builtin_vars`），没有等价的命令行；门禁是一条 bun 测试 spawn `python3` 做 `compile`，没有 `python3` 时直接失败。
