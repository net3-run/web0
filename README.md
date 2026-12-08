[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# blink_webview

剪裁版 Chromium 客户端，加一套把 Rust 函数注入 V8 的插件 SDK。

客户端加载本地文件或网址就能启动，网页表现和 Chrome 一致，没有地址栏、书签这些只属于浏览器的东西。五个平台都是单进程多线程。

用 Rust 写插件，编译成动态库，页面里的 JS 直接调用插件函数：同步直调，支持异步，二进制零拷贝，Rust 侧的对象交给 V8 的垃圾回收管理。

内核钉在一个 Chromium 发行 tag 上，每项网页能力是一个特性。默认全部打开，需要更小的体积，就关掉不要的特性自己编译。架构与排期见 [issue/index.md](./issue/index.md) 与 [issue/todo/README.md](./issue/todo/README.md)。

- [仓库布局](#仓库布局)
- [开发](#开发)
- [同步内核源码](#同步内核源码)
- [打补丁](#打补丁)
- [生成构建参数](#生成构建参数)

## 仓库布局

| 目录 | 内容 |
|---|---|
| `crate/` | 插件 SDK 的三个 Rust 包：`blink-plugin-sys`、`blink-plugin`、`blink-plugin-derive` |
| `template/plugin/` | 插件工程模板 |
| `embed/` | 客户端与插件宿主，挂进内核构建图的 C++ 层 |
| `engine/` | 内核版本、同步配置与源码树；卡片里形如 `./engine/src/<路径>:<行号>` 的引用都对着它 |
| `patch/` | 按模块拆分的补丁规则，`patch.js` 是引擎 |
| `script/` | 特性表、构建参数生成器与源码同步脚本 |
| `tool/` | 规划、引用与特性矩阵的校验工具 |
| `issue/` | 架构总纲与开发卡片 |

## 开发

```bash
./init.sh   # 拉取共享脚本 sh/ 并信任 mise 配置
./test.sh   # JS 与 Rust 测试
```

提交前跑 `./sh/clippy.sh`。

改动规划文档、特性表或 `embed/blink_wv.gni` 之后跑校验，三个都以退出码 `0` 表示通过：

```bash
bun tool/issuePlanCheck.js
bun tool/issueRefCheck.js
bun tool/featureMatrixCheck.js
```

## 同步内核源码

先看计划，再执行。首次同步约 30 GB，需要能访问 AtomGit、googlesource、cipd 与 GCS。

```bash
bun script/chromiumSync.js --dry-run
bun script/chromiumSync.js --init --sync
```

首次同步要求 PATH 上有 `gclient`（depot_tools）。DEPS 会把发行 tag 钉住的 depot_tools 拉进源码树，同步的最后一步给它补上引导程序，之后的同步直接用 `engine/src/third_party/depot_tools`，不依赖外部副本。

源码树在仓库里登记为子模块 `engine/src`，但设了 `update = none`：完整历史有几十 GB，`git submodule update` 会跳过它，只由同步脚本按发行 tag 浅取一层。

- `--init`：建源码树、远端、源码根里指向 `embed/` 的软链 `src/blink_webview` 与 `engine/.gclient`。
- `--sync`：五步，按 `engine/chromium.ver` 的 tag 浅取，同步依赖，清理残留，跑 hook，初始化树内的 depot_tools；结束时补建软链，`git clean` 会删掉它。
- `--tag <ver>`：切到另一个发行 tag，并写回 `engine/chromium.ver`。
- `--target-os <os,...>`：在主机系统之外追加目标平台。
- `--remote <url>`：源码远端，默认 AtomGit 上的 `net3/chromium`。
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

```bash
bun script/gnGen.js --gni
bun script/gnGen.js --target aarch64-apple-darwin --features preset-full,jit --dry-run
```

- `--gni`：按特性表重新生成 `embed/blink_wv.gni`。
- `--target <triple>`：目标三元组，默认主机。
- `--features <a,b,...>`：激活的特性，预设与蕴含自动展开。
- `--dry-run`：只打印构建键与 `args.gn`；不带则写入 `engine/out/<构建键>/args.gn`，随后用源码树自带的 `gn gen` 核对参数，有对不上的以退出码 `5` 结束。源码树未同步时跳过核对。
- `--cc-wrapper <name>`、`--no-cc-wrapper`：指定编译器缓存，或不写。
- `--ver <tag>`、`--out <dir>`、`--src <dir>`：覆盖内核版本、输出目录与源码根。

