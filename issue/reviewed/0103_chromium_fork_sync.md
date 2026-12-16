# 0103 Chromium 源码同步与子仓挂载

目标包: engine
目标文件: ./engine/.gclient, ./engine/chromium.ver, ./script/chromiumSync.js, ./script/chromiumSync.test.js, ./.gitmodules, ./.gitignore
前置依赖: 0101

## 一、闭环目标

把 Chromium `161.0.8207.0` 的源码与 DEPS 依赖拉到 `engine/src`，供打补丁与编译使用。主仓只记录 submodule 指针与 `engine/chromium.ver`；没有拉源码的用户照常使用预构建，仓库体积不受影响。

## 二、核心设计与规范要求

1. 版本钉发行 tag，不钉 `chrome/VERSION`：同一个版本号对应多个提交，`refs/tags/161.0.8207.0` 才是发布点。`engine/chromium.ver` 只存 `161.0.8207.0`。
2. `engine/.gclient` 只管依赖与 hook，不移动 src 的 HEAD：`managed: False`，`custom_vars` 带 `checkout_configuration: "small"`（上游官方的瘦身开关），`target_os` 是主机系统加 `--target-os` 的并集。不写已废除的 `safesync_url`，也不逐条写 `custom_deps` 跳过 third_party：DEPS 里是几百个逐目录条目，没有整树的键。文件由 `bun script/chromiumSync.js --init` 按主机与参数渲染；仓库里带的是 macOS 主机的默认件，其它主机或需要额外平台时先跑 `--init`。
3. `script/chromiumSync.js` 沿用 thorium 验证过的流程，分五步：按 tag 浅取并 `git checkout --detach --force`；`gclient sync --no-history --force --reset --nohooks --delete_unversioned_trees`；`git clean -ffd`；`gclient runhooks`；`ensure_bootstrap`。最后一步初始化同步带进树的 depot_tools，只下载它缺的引导程序、不动它的检出；在那之前树内的 `gn`、`gclient` 与 `ninja` 都停在“未初始化”上。
   - 参数：`--init`（建目录、远端、软链与 `.gclient`）、`--sync`（五步）、`--tag <ver>`（切版本并写回 `engine/chromium.ver`）、`--target-os <os,...>`、`--remote <url>`、`--nohooks`、`--dry-run`。
   - 不带 `--init` 与 `--sync` 时只是计划：打印 `.gclient` 与每条命令，不动任何文件。真实执行必须显式给出，避免裸跑触发 30 GB 下载。
   - checkout 之后立刻核对：`git rev-parse HEAD` 必须等于 `refs/tags/<ver>` 指向的提交。按退出码与提交号判定，`git rev-parse` 失败时的报错文本不能当提交号。不一致就终止，不进入下载。
   - 退出码：`1` 未知选项或缺值，`2` 未知 `target_os` 或非构建主机，`3` tag 不是四段数字，`4` 找不到 `gclient`，`5` HEAD 不是 tag，`6` git 或 gclient 命令失败，`7` 源码根里的 `web0` 不是那根软链。
   - 开头找 `gclient`：先用源码树自带的 `engine/src/third_party/depot_tools`（DEPS 拉进来的、发行 tag 钉住的版本），没有再找 `PATH`，都没有就报错并给出安装文档地址，不自动安装。只有首次同步需要外部 `gclient`。检查在任何写盘之前：一台没有 `gclient` 的机器上 `--init --sync` 零写入。命令输出直通终端，长下载能看到进度。
   - 网络分三类：git、cipd、GCS。clang 工具链与 sysroot 是 DEPS 的 GCS 依赖而不是 hook，`--nohooks` 省不掉它们；不得用 `--ignore-dep-type` 跳过，否则无法编译。
   - mac 必需的 hook：`mac_toolchain`、`lastchange` 系列、`vpython3_common`、`landmines`、`dsymutil`。带 `--nohooks` 同步之后必须补 `gclient runhooks`。编译还依赖 Xcode 的 Metal 工具链，它不随 DEPS 与 hook 进树，见 0201。
   - 线路抖动时 `gclient sync` 会把拉不下来的仓库挪到 `engine/_bad_scm` 并以退出码 `6` 结束，原样重跑即可，已下载的部分都保留。
4. `engine/src` 作为 submodule 挂载，外层只记 HEAD：`.gitmodules` 里 `update = none`，`git submodule update --init --recursive` 会跳过它，完整历史有几十 GB，源码只由本脚本按 tag 浅取一层；`ignore = dirty` 让 `patch.js` 在树里的改动不进外层的 `git status`，HEAD 偏离指针时才提示。Chromium 161 的 src 自身已是 submodule 迁移态，内层依赖由 gclient 负责。已有的检出不会被重新 `git init`：`--init` 只在目录不是 git 仓库时建仓，远端与 `--remote` 不同时改写 `origin`。
5. `engine/src/web0` 是软链，指向仓库的 `embed/` 目录，让它成为构建图里的 `//web0`。GN 没有把源码根之外的目录挂成目标的机制，CEF 也是把目录放进 `src/` 再打补丁接线；GN 的 `//` 只解析到源码根 `engine/src`，软链因此必须建在源码根里。`--init` 建它，每次同步的最后再补建一次：第三步的 `git clean -ffd` 会删掉未跟踪的软链。同名路径不是这根软链时不覆盖，以退出码 `7` 报告。实测（2026-12-08）：`args.gn` 里 `import("//web0/web0.gni")` 经树内 `gn gen` 通过。
6. 源码远端是 AtomGit `net3` 上的 Chromium fork `net3/chromium`，经仓库所有者同意后用 `ag-cli` 从站内的 GitHub 镜像 `gh_mirrors/chr/chromium` fork 而来。`--remote` 可以指回官方源或镜像。fork 在服务端是异步填充的，不必等它：本地检出照常从源仓库克隆，改 `origin` 即可继续开发。填充完成后 fork 带上了镜像的全部发行 tag（2026-12-08 实测 40219 个），钉住的 tag 不必另建。
7. `.gitignore` 排除 `engine/src/` 里的全部内容（连同软链，指针本身入库）、`engine/out/`、`engine/patch_state.json`、gclient 写出的 `engine/.gclient_*` 文件，以及它的包缓存 `engine/.cipd/`、索引 `engine/.gcs_entries` 与隔离目录 `engine/_bad_scm/`。

## 三、测试

- `script/chromiumSync.test.js`：
   - `target_os` 展开、去重、大小写与未知值；`.gclient` 逐字节。
   - 五步命令逐字，`--nohooks` 去掉 hook 那一步的命令。
   - 夹具仓库里 HEAD 偏离 tag、落在 tag 上、tag 不存在三种判定。
   - `--init` 建目录、远端与源码根里的软链，二次运行只改远端，全程不联网。
   - 用桩 `git` 与 `gclient` 跑完整同步：第三步的 clean 删掉软链，同步结束时补建；同名路径是普通目录时报 `7` 且不删除。
   - 清空 PATH 时 `--sync` 与 `--init --sync` 都拒绝执行且零写入；tag 校验与 `--tag` 写回，干跑不写。
   - 源码树自带的 `gclient` 优先于 `PATH` 上的，都没有时为空。
   - 命令行计划逐项打印，`engine/` 不新增文件。

## 四、相对参考路径

- `./engine/src/chrome/VERSION:1`（160 树上此行是 `MAJOR=160`；本卡验收记录的 `MAJOR=161` 是 161 同步时的观察）
- `./engine/src/DEPS:72`
- `./engine/src/third_party/depot_tools/gclient.py:5527`
- `../git/thorium/gclient`
- `../git/thorium/chromium_sync.py:174`
- `../git/thorium/chromium_sync.py:388`
- `../git/thorium/chromium_sync.py:465`

## 五、验收标准与执行命令

- `bun test script/` 全绿；`bun script/chromiumSync.js --dry-run` 输出正确的 `.gclient` 与五步命令。
- 首次真实同步已完成（2026-12-08，Chromium 官方源）：`engine/src` 32 GB，HEAD 是 tag 的提交，V8、Skia、ICU 与 depot_tools 都落在 DEPS 钉住的版本上，`engine/src/v8/BUILD.gn`、`engine/src/third_party/skia/gn/skia.gni`、`engine/src/third_party/icu/BUILD.gn` 与 `engine/src/third_party/blink/renderer/core/BUILD.gn` 俱在；`bun patch.js --check --root ./engine/src` 报 0 条规则，树内的 `gn gen` 3.8 秒通过。
- fork 已建并填充（2026-12-08，`net3/chromium`）：`.gitmodules` 与 `--remote` 都指向它，本地 `origin` 与 `engine/.gclient` 已切换；`refs/tags/161.0.8207.0` 指向 `ecaa1008cdedb70fe34d9dd37811d3330e583cb9`，与本地 HEAD 一致。从空目录执行 `git fetch --depth=1 origin tag 161.0.8207.0` 通过：浅仓库，包 1.37 GiB，约 12 分钟。
