[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# blink_webview

把 Chromium 剪成一个客户端：去掉地址栏、书签这些只属于浏览器的东西，加载本地文件或网址就能启动，网页表现和 Chrome 一致。五个平台都是单进程多线程。

再给 V8 配一套插件接口。用 Rust 写函数，编译成动态库，页面里的 JS 直接调用：同步直调，支持异步，二进制零拷贝，Rust 侧的对象交给 V8 的垃圾回收。

内核钉在一个 Chromium 发行 tag 上，每项网页能力是一个特性。默认全部打开，要更小的体积，就关掉不要的特性自己编译。

架构与排期见 [issue/index.md](./issue/index.md)，开发按 [issue/todo](./issue/todo/README.md) 的卡片推进。

- [仓库布局](#仓库布局)
- [开发](#开发)
- [同步内核源码](#同步内核源码)
- [打补丁](#打补丁)
- [生成构建参数](#生成构建参数)

## 仓库布局

| 目录 | 内容 |
|---|---|
| `embed/` | 客户端与插件宿主，挂进内核构建图的 C++ 层 |
| `engine/` | 内核版本、同步配置与源码树 |
| `crate/` | 插件 SDK 的三个 Rust 包：`blink-plugin-sys`、`blink-plugin`、`blink-plugin-derive` |
| `patch/` | 补丁规则，`patch.js` 是入口 |
| `script/` | 源码同步与构建参数生成器 |
| `tool/` | 规划、引用与特性的校验工具 |
| `lib/` | 各处脚本共用的代码 |
| `issue/` | 架构总纲与开发卡片 |

脚本只有入口放在目录根上，其余代码都在该目录的 `lib/` 里，纯函数与读写文件的函数分开。跨目录共用的放仓库根的 `lib/`。

## 开发

```bash
./init.sh   # 拉取共享脚本 sh/，信任 mise 配置
./test.sh   # JS 与 Rust 测试
```

测试只走 `./test.sh`。它跳过了 `engine/` 里 Chromium 自带的测试文件，直接跑 `bun test` 会把它们扫进来。

提交前跑 `./sh/clippy.sh`。

改过规划文档、特性表或 `embed/*.gni` 之后跑校验，三个都以退出码 `0` 表示通过：

```bash
bun tool/issuePlanCheck.js
bun tool/issueRefCheck.js
bun tool/featureMatrixCheck.js
```

- `issuePlanCheck`：卡片格式、依赖与工期表。
- `issueRefCheck`：卡片引用的路径与行号。
- `featureMatrixCheck`：特性表、总纲里的矩阵与生成的 gni 三方一致。

## 同步内核源码

先看计划，再执行。首次同步约 30 GB，需要能访问 AtomGit、googlesource、cipd 与 GCS。

```bash
bun script/chromiumSync.js --dry-run
bun script/chromiumSync.js --init --sync
```

首次同步要求 PATH 上有 `gclient`（depot_tools）。DEPS 会把发行 tag 钉住的 depot_tools 拉进源码树，同步的最后一步给它补上引导程序，之后的同步直接用 `engine/src/third_party/depot_tools`，不依赖外部副本。

源码树登记为子模块 `engine/src`，设了 `update = none`：完整历史有几十 GB，`git submodule update` 会跳过它，只由同步脚本按发行 tag 浅取一层。

`git fetch` 与 `git pull` 默认会递归进子模块。源码树是浅检出，取回的提交指向一个它没有的指针时，git 会去 Chromium 的远端取那个提交，能卡上几分钟。`./init.sh` 与 `--init` 把本仓库的 `fetch.recurseSubmodules` 设为 `false`，这个开关只认本地配置，写进 `.gitmodules` 无效。

- `--init`：建源码树、远端、源码根里指向 `embed/` 的软链 `src/blink_webview` 与 `engine/.gclient`。
- `--sync`：五步，按 `engine/chromium.ver` 的 tag 浅取，同步依赖，清理残留，跑 hook，初始化树内的 depot_tools；结束时补建软链，`git clean` 会删掉它。
- `--tag <ver>`：切到另一个发行 tag，并写回 `engine/chromium.ver`。
- `--target-os <os,...>`：在主机系统之外追加目标平台。
- `--remote <url>`：源码远端，默认 [AtomGit 上的 net3/chromium](https://atomgit.com/net3/chromium)。
- `--nohooks`：同步之后不跑 hook。
- `--dry-run`：只打印，不动任何文件。

## 打补丁

上游没有开关的硬编码，由补丁改成受构建参数控制。补丁按源码特征定位，不按行号。同步会清掉补丁，每次同步之后重新打。

```bash
bun patch.js --check
bun patch.js --apply
```

- `--check`：整棵源码树必须全未打或全已打，锚点漂移时逐条报告。
- `--apply`：先在内存里套用全部规则，全部通过才写盘。
- `--revert`：按状态文件还原。
- `--module <file>`：临时加载一个尚未登记的补丁模块。
- `--root <dir>`：源码树，默认 `engine/src`。
- `--embed <dir>`：新增文件模板所在目录，默认 `embed/patch`。
- `--state <file>`：状态文件，默认 `engine/patch_state.json`。
- `--tag <ver>`：写入状态文件的内核 tag，默认取 `engine/chromium.ver`。

## 生成构建参数

特性与预设的定义见 [issue/index.md](./issue/index.md) 第四节，默认构建是 `preset-full,jit`。

```bash
bun script/gnGen.js --gni
bun script/gnGen.js --features preset-full,jit --dry-run
```

- `--gni`：按特性表重新生成 `embed/blink_wv.gni` 与 `embed/blink_wv_flag.gni`。
- `--features <a,b,...>`：激活的特性，预设与蕴含自动展开。
- `--target <triple>`：目标三元组，默认主机。
- `--dry-run`：只打印构建键与 `args.gn`。不带则写入 `engine/out/<构建键>/args.gn`，随后用源码树自带的 `gn gen` 核对参数，有对不上的以退出码 `5` 结束；源码树未同步时跳过核对。
- `--cc-wrapper <name>`、`--no-cc-wrapper`：指定编译器缓存，或不写。
- `--ver <tag>`、`--out <dir>`、`--src <dir>`：覆盖内核版本、输出目录与源码根。

