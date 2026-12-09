[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0

把 Chromium 剪成一个客户端：去掉地址栏、书签这些只属于浏览器的东西，加载本地文件或网址就能启动，网页表现和 Chrome 一致。五个平台都是单进程多线程。

单进程是定下的取舍，代价是没有崩溃隔离：页面内核或插件崩溃，客户端跟着崩溃。

再给 V8 配一套插件接口。用 Rust 写函数，编译成动态库，页面里的 JS 直接调用：同步直调，支持异步，二进制零拷贝，Rust 侧的对象交给 V8 的垃圾回收。

内核钉在一个 Chromium 发行 tag 上，每项网页能力是一个特性。默认全部打开，要更小的体积，就关掉不要的特性自己编译。

架构与排期见 [issue/index.md](./issue/index.md)，开发按 [issue/todo](./issue/todo/README.md) 的卡片推进。

- [仓库布局](#仓库布局)
- [开发](#开发)
- [同步内核源码](#同步内核源码)
- [打补丁](#打补丁)
- [生成构建参数](#生成构建参数)
- [构建客户端](#构建客户端)
- [运行客户端](#运行客户端)
  - [命令行开关](#命令行开关)
  - [配置文件](#配置文件)

## 仓库布局

| 目录 | 内容 |
|---|---|
| `embed/` | 客户端与插件宿主，挂进内核构建图：`client/`、`platform/`、`include/` 是接 `//content` 与平台的 C++ 与 ObjC，`rust/` 是判定逻辑的树内 crate，先是策略引擎 `web0_policy` |
| `engine/` | 内核版本、同步配置与源码树 |
| `crate/` | Rust 包，按给谁用分组：`sdk/` 是插件 SDK（`web0_plugin_sys`、`web0_plugin`、`web0_plugin_derive`），`tool/` 是应用脚手架的工具链（`web0_cfg`、`web0_icon`） |
| `app/` | 应用，一个目录一个包：`sysinfo` 是参考应用，包旁边是清单 `web0.nt`、页面 `ui/`、图标 `asset/` |
| `patch/` | 补丁：`patch.js` 是入口，`rule/` 里一个上游子系统一个规则文件，`lib/` 是引擎 |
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

源码树不进本仓库：`engine/src/` 在 `.gitignore` 里，只由同步脚本按 `engine/chromium.ver` 的发行 tag 浅取一层，完整历史有几十 GB。也因此不要在仓库根跑 `git clean -fdx`，它会连这棵树一起删。

- `--init`：建源码树、远端、源码根里指向 `embed/` 的软链 `src/web0` 与 `engine/.gclient`。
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
bun script/gnGen.js --gen
bun script/gnGen.js --features preset-full,jit --dry-run
```

- `--gen`：按特性表重新生成 `embed/web0.gni`、`embed/web0_flag.gni` 与 Rust 侧的特性表 `crate/tool/cfg/src/table.rs`。
- `--features <a,b,...>`：激活的特性，默认 `preset-full,jit`，预设与蕴含自动展开。
- `--target <triple>`：目标三元组，默认主机。
- `--dry-run`：只打印构建键与 `args.gn`。不带则写入 `engine/out/<构建键>/args.gn`，随后用源码树自带的 `gn gen` 核对参数，有对不上的以退出码 `5` 结束；源码树未同步时跳过核对。
- `--cc-wrapper <name>`、`--no-cc-wrapper`：指定编译器缓存，或不写。
- `--ver <tag>`、`--out <dir>`、`--src <dir>`：覆盖内核版本、输出目录与源码根。

## 构建客户端

```bash
bun script/build.js
```

一条命令走完三步：写 `args.gn`、`gn gen` 核对参数、调 ninja 编客户端 `web0`。产物在 `engine/out/<构建键>/web0.app`。目前只有 macOS 有客户端目标，其余平台随各自的卡加入。

首次是全量编译，以小时计；之后同一特性组合只重编改动的部分。

编译前要装 Xcode 的 Metal 工具链，ANGLE 编着色器要用，Xcode 默认不带：

```bash
xcodebuild -downloadComponent MetalToolchain
```

- `--features <a,b,...>`：激活的特性，默认 `preset-full,jit`。
- `--target <triple>`：目标三元组，默认主机。
- `--dry-run`：打印构建键、`args.gn` 的路径与 ninja 的完整命令行，不编译。
- `ninja_target...`：客户端之外还要编的 ninja 目标，多个用逗号分开。
- `--cc-wrapper <name>`、`--no-cc-wrapper`：指定编译器缓存，或不写。
- `--ver <tag>`、`--out <dir>`、`--src <dir>`：覆盖内核版本、输出目录与源码根。

`gn` 与 `ninja` 都取源码树里的版本。PATH 上的 ninja 写出的构建日志版本不同，新旧日志对不上时，一次增量会变成全量。宿主导出的 `GOROOT`、`GOTOOLCHAIN` 在调 ninja 前被清掉，Dawn 生成源码用的是树内的 Go。

退出码 `5` 是 `gn gen` 没过，报错取 `gn` 输出里出错的那几行；`6` 是源码树里没有 ninja，即还没同步；`7` 是 ninja 失败；`8` 是写 `args.gn` 或拉起命令失败。

macOS 上的客户端是一个 `web0.app`：可执行文件在 `Contents/MacOS/`，pak、ICU 数据与 V8 快照在 `Contents/Resources/`。后两样 `//content` 只在 bundle 里找，直接从构建目录启动即可，挪动要整个 bundle 一起挪。

## 运行客户端

每个位置参数开一个窗口：是网址就照开，否则当作文件路径，相对路径从工作目录算起。没有参数时读可执行文件旁边的 `client.json`，两样都没有就开一个空白页。

```bash
engine/out/<构建键>/web0.app/Contents/MacOS/web0 ./index.html https://example.com
```

窗口只有内容区，没有地址栏与标签页。页面调用 `window.open` 也开新窗口：带标题栏，尺寸取页面要的，页面没写的那一边取配置里的窗口尺寸。最后一个窗口关掉，客户端就退出；⌘Q、⌘W 与 Dock 上的退出都先关窗口。退出时先销毁全部页面，再走 `//content` 的关停顺序。

- 默认的 `navigator.userAgent` 在 `Chrome/` 之前带 `<name>/<版本>`，`name` 取自配置文件，缺省是 `web0/0.1.0`；品牌列表多一项。给了 `--user-agent` 就原样用。
- 本地文件按 `file://` 直接加载，遵守同源策略，页面取不到别的本地文件。多文件的应用走 `app://localhost/`：配置里 `app` 指向应用的目录，站点只有这一个来源，页面是安全上下文，可以 `fetch` 相对路径、开 Worker 与 Service Worker。路径不许跑出目录，符号链接指出去的一律拒绝。
- 加载失败时窗口显示错误页，带重试链接，日志里有一行 `web0: <网址> did not load: <错误>`。
- 配置文件读不了或有错时不起窗口，退出码是 `2`，原因写在标准错误输出里的一行 `web0: <文件>: <原因>`。
- 退出不经过 AppKit。脚本用 `osascript -e 'tell application id "org.web0.client" to quit'` 结束客户端时，它向脚本报「用户已取消」（-128），进程照常退出，等进程结束就行，不要重试。
- 页面的权限由配置里的 `policy` 规则表回答：规则只写允许，没有规则允许的一律拒绝，不弹提示。`getUserMedia` 与设备名问的是同一张表；屏幕捕获没有面板可选，一律拒绝。
- 脚本对话框不弹面板：`alert` 立即返回，`confirm` 得到 `false`，`prompt` 得到 `null`，离开确认直接放行。页面要自己的对话框，在页面里做。
- 文件选择在 `file-dialog` 特性打开时弹系统的面板，关时页面得到「没有选中」。File System Access 的 `showOpenFilePicker` 一族走同一个面板。
- 右键没有菜单：页面要自己的菜单就处理 `contextmenu` 事件。剪切、拷贝、粘贴与全选走 Edit 菜单和它们的快捷键，View 菜单里有缩放。
- 下载没有目标路径，以失败告终，等它的卡接入。

### 命令行开关

其余开关原样交给 Chromium，下面是客户端自己的。带值的开关有两种写法：`--config=<文件>`，或者 `--config <文件>`。

- `--config`：配置文件。不带时找可执行文件旁边的 `client.json`。命令行上的参数优先于配置文件。
- `--window-size`：内容区的宽与高，单位是点，写成 `1024,768` 或 `1024x768`。每边至少 400 与 300，至多 16384。
- `--frameless`：窗口没有标题栏与边框，页面自己画。⌘W 与 ⌘Q 照样关得掉它。
- `--fullscreen`：启动就是全屏。
- `--test`：测试模式，给一个页面或一个清单。页面写到控制台的内容转到标准输出，一行一条，形如 `info: 已就绪 (http://127.0.0.1/keys.html:10)`。给页面时不读配置文件。文件选择也不弹面板，要弹的内容写进日志，形如 `web0: file chooser, open .png`。

窗口开在当前看不见的空间里（比如前台应用是全屏）时，Chromium 把它当作被遮挡，不出帧。测试模式自己追加 `--disable-backgrounding-occluded-windows` 与 `--disable-renderer-backgrounding`，要截图验证就用它启动；1502 之后走离屏渲染。

测试模式读窗口尺寸要以页面自报的为准。锁屏时系统把桌面上的窗口按 0.9 报告给窗口服务器，还拒绝截取窗口图像，页面里的视口不受影响。

### 配置文件

`client.json` 是一个 JSON 对象，允许注释。里面的相对路径以配置文件所在目录为起点。

```json
{
  "name": "Pet Demo",
  "app": "../app",
  "window": { "width": 1024, "height": 768 },
  "policy": { "rule_li": [ { "origin": "app://*", "allow": ["*"] } ] }
}
```

- `name`：客户端名，是窗口标题的缺省值，也进 User-Agent。进 User-Agent 时只留下字母、数字、`.`、`_` 与 `-`，删完为空时用 `web0`。
- `start`：启动时打开的页面，是相对配置文件的本地路径，或者一个网址。给了 `app` 时是从站点根算起的路径，不写就开站点的根。命令行上给了位置参数时以位置参数为准。
- `new_window`：页面能否开新窗口，缺省为真。为假时 `window.open` 返回 `null`。
- `window`：启动窗口的形态。`width` 与 `height` 是内容区尺寸，`frameless` 与 `fullscreen` 同上面的开关，取值是 `true` 或 `false`。
- `policy`：权限与模块导入的规则表。`rule_li` 里每条是一个 `origin` 模式加一份 `allow` 名单，比如 `{ "origin": "https://*.example.com", "allow": ["camera", "plugin:sysinfo"] }`。规则只写允许，默认拒绝；写错的规则是配置错误，原因里说是第几条。模式的写法与权限名见 `embed/rust/policy/README.md`。
- `app`：应用的目录，映射成站点 `app://localhost/`。相对配置文件；不是目录是配置错误。
- `plugin_li`：插件列表，写插件名或库路径。写名时按 `<可执行文件目录>/plugin/<名字>/libweb0_<名字>.<后缀>` 查找，写路径时相对配置文件。
- `plugin_scheme`：页面导入插件的协议名，缺省是 `web0`。
- `origin_li`：允许导入插件的来源列表。

`plugin_li`、`plugin_scheme`、`origin_li` 三项客户端现在只读取与保存，0302 接入之后才生效。

