[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0

把 Chromium 剪成一个客户端：去掉地址栏、书签这些只属于浏览器的东西，加载本地文件或网址就能启动，网页表现和 Chrome 一致。五个平台都是单进程多线程。

单进程是定下的取舍，代价是没有崩溃隔离：页面内核或插件崩溃，客户端跟着崩溃。

再给 V8 配一套插件接口。用 Rust 写函数，编译成动态库，页面里的 JS 直接调用：同步直调，支持异步，二进制零拷贝，Rust 侧的对象交给 V8 的垃圾回收。

内核钉在一个 Chromium 发行 tag 上，每项网页能力是一个特性。默认全部打开，要更小的体积，就关掉不要的特性自己编译。

架构与排期见 [issue/index.md](./issue/index.md)，开发按 [issue/todo](./issue/todo/README.md) 的卡片推进。

- [体积与性能](#体积与性能)
- [仓库布局](#仓库布局)
- [开发](#开发)
- [同步内核源码](#同步内核源码)
  - [差链路](#差链路)
- [打补丁](#打补丁)
- [生成构建参数](#生成构建参数)
- [构建客户端](#构建客户端)
- [运行客户端](#运行客户端)
  - [命令行开关](#命令行开关)
  - [启动脚本](#启动脚本)
  - [窗口与能力](#窗口与能力)
  - [页面里的内置模块](#页面里的内置模块)
  - [插件](#插件)
  - [插件开发台](#插件开发台)

## 体积与性能

macOS 基线，Chromium 160.0.8195.35，`preset-full,jit`：`web0.app` 裸体积 163.8 MB，压缩后 55.1 MB；同机 Chrome 159 分别是 754.2 MB 与 282.3 MB。可执行文件占裸体积的 89%，裁剪的余地主要在链接进来的代码里。开 `opt-size` 后裸体积 144.6 MB，压缩后 49.6 MB（在 161 的基线上量的）。

运行期在同一构建上实测：主脚本调一次窗口服务再拿到结果 0.118 ms，从 `open` 返回到 `ready` 100 ms；拖动 3 秒，页面发出 361 次 `move`，主脚本收到 353 个 `moved`，1 万次 `move` 突发只合并成 2 个事件。

量法、分档与按符号的体积归因见 [issue/baseline_mac.md](./issue/baseline_mac.md)。

## 仓库布局

| 目录 | 内容 |
|---|---|
| `embed/` | 客户端与插件宿主，挂进内核构建图：`client/`、`platform/`、`include/` 是接 `//content` 与平台的 C++ 与 ObjC，`rust/core/` 是纯 Rust 的判定层 `web0_core`：能力词表、策略、来源、站点与 MIME |
| `engine/` | 内核版本、同步配置与源码树 |
| `crate/` | Rust 包，按给谁用分组：`sdk/` 是插件 SDK（`web0_plugin_sys`、`web0_plugin`、`web0_plugin_derive`），`tool/` 是工具链（`web0_cfg`、`web0_icon`、`web0_engine`） |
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
- `--sync`：按 `engine/chromium.ver` 的 tag 浅取，预取依赖（见「差链路」），同步依赖，清理残留，跑 hook，初始化树内的 depot_tools；结束时补建软链，`git clean` 会删掉它。
- `--tag <ver>`：切到另一个发行 tag，并写回 `engine/chromium.ver`。
- `--target-os <os,...>`：在主机系统之外追加目标平台。
- `--remote <url>`：取 tag 的源码远端，默认是树的 `origin`（首次是 [AtomGit 上的 net3/chromium](https://atomgit.com/net3/chromium)）。镜像落后上游时换成 [GitHub 上的 chromium/chromium](https://github.com/chromium/chromium) 这样的完整远端，树的 `origin` 不动；带 `--init` 时才同时把 `origin` 与 `engine/.gclient` 指向它。
- `--nohooks`：同步之后不跑 hook。
- `--dry-run`：只打印计划与每一步的命令，不动任何文件。

### 差链路

在容易断的国际链路上，gclient 的整仓长传输几乎走不到头。`--sync` 在取出 tag 之后、`gclient sync` 之前先做预取，把长传输拆小：

- 按 DEPS 逐仓核对钉住的版本，缺哪版就浅取哪版。gclient 建的子仓没有任何 ref，取包时把本地 HEAD 报成 have（`--negotiation-include=HEAD`），服务端只发两版之间的差量。
- 整包仍传不完的仓改走分批：先 `--filter=blob:none` 取提交与目录树，缺的 blob 64 个一批向临时的 promisor 远端要，一批失败对半拆，配置取完即删。
- GCS 对象（clang 等）按 DEPS 里的 sha256 与 size 断点续传，下载完交给 gclient 自己的下载逻辑校验、解包、写标记，标记齐了同步时自动跳过。
- 走网络的调用统一带 45 秒低速放弃与 HTTP/1.1，代理与直连交替重试；代理只从环境变量读，不写任何 git 配置。
- CIPD 包不是 web0 的构建输入：`chromiumBump.js --sync --skip-cipd` 把它们留给下一次正常同步，日志里列出被跳过的包。

同步命令自带 `UV_CONCURRENT_DOWNLOADS=2` 与 `UV_HTTP_TIMEOUT=300`，hook 里 uv 的下载在差链路上不再整体超时。

升级内核走 `bun script/chromiumBump.js`，默认只报告：稳定通道的最新版本、补丁有没有漂移、上游的 GN 参数是否都还被读到。`--sync` 把源码树带到目标 tag，目标默认取通道最新的稳定版，`--tag <ver>` 另行指定，同步取 tag 的远端同样用 `--remote` 给；`--dry-run` 只打印同步的计划；`--skip-cipd` 见「差链路」；`--build` 接着把四个预设各编一遍；`--strict` 把漂移与没被读到的参数当成错误。钉着的版本比稳定通道还新时不算降级，树停在原地，直到通道追上它。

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

退出码 `5` 是 `gn gen` 没过，参数未声明时报参数名（一次一个），其余报错取 `gn` 输出里出错的那几行；`6` 是源码树里没有 ninja，即还没同步；`7` 是 ninja 失败；`8` 是写 `args.gn` 或拉起命令失败。

macOS 上的客户端是一个 `web0.app`：可执行文件在 `Contents/MacOS/`，pak、ICU 数据与 V8 快照在 `Contents/Resources/`。后两样 `//content` 只在 bundle 里找，直接从构建目录启动即可，挪动要整个 bundle 一起挪。

## 运行客户端

入口只有一个：启动脚本 `.js` 或 `.mjs`。它的目录就是站点 `app://localhost/` 的根。不带参数时用工作目录的 `main.js`，没有就找可执行文件旁边的 `main.js`；两处都没有就报错退出。页面不再是命令行入口：加载哪个 HTML、开什么窗口，都由启动脚本 `import { open } from 'web0:window'` 后调 `open` 决定。

```bash
engine/out/<构建键>/web0.app/Contents/MacOS/web0 ./main.js
engine/out/<构建键>/web0.app/Contents/MacOS/web0 ./main.js arg1 arg2
```

窗口只有内容区，没有地址栏与标签页。页面调用 `window.open` 不建窗口，返回 `null`：1604 接上启动脚本的 `new_window` 事件之后才由应用决定。透明窗口仍然接收鼠标：透明区域不会自动透传，要透传，页面先 `import { self, shapeSet } from 'web0:window'`，用同步的 `self()` 拿到自己的句柄 `const win = self()`，再调 `shapeSet(win, { accept_events: false })`；拖拽由页面 pointer 事件加 `move(win, x, y)` 完成，不用 `-webkit-app-region`，没有绝对定位的 Wayland 用 `drag(win)` 回退。最后一个窗口关掉，客户端就退出；⌘Q、⌘W 与 Dock 上的退出都先关窗口。退出时先销毁全部页面，再走 `//content` 的关停顺序。

- 默认的 `navigator.userAgent` 在 `Chrome/` 之前带 `web0/0.1.0`；品牌列表多一项。这个版本在渲染器预热时就定了，启动脚本的 `name` 改不到它。给了 `--user-agent` 就原样用。
- 页面走 `app://localhost/`：入口 JS 所在目录就是站点根，也是唯一的来源，页面是安全上下文，可以 `fetch` 相对路径、开 Worker 与 Service Worker。路径不许跑出目录，符号链接指出去的一律拒绝。`open` 的 `url` 写相对路径时从站点根算起。
- 加载失败时窗口显示错误页，带重试链接，日志里有一行 `web0: <网址> did not load: <错误>`。
- 入口不是 `.js`/`.mjs`、文件不存在、或它的目录打不开时不起窗口，退出码是 `2`，原因写在标准错误输出里的一行 `web0: <原因>`。
- 退出不经过 AppKit。脚本用 `osascript -e 'tell application id "org.web0.client" to quit'` 结束客户端时，它向脚本报「用户已取消」（-128），进程照常退出，等进程结束就行，不要重试。
- 页面的权限由启动脚本的 `allow` 规则回答：规则只写允许，没有规则允许的一律拒绝，不弹提示。`getUserMedia` 与设备名问的是同一张表；屏幕捕获没有面板可选，一律拒绝。没有 `allow` 调用时只有一条隐式规则：`app://localhost` 能导入随包插件，任何页面都没有浏览器权限；`allow` 在它之上追加。规则在第一个窗口之前冻结，之后再加抛 `StateError`。
- 脚本对话框不弹面板：`alert` 立即返回，`confirm` 得到 `false`，`prompt` 得到 `null`，离开确认直接放行。页面要自己的对话框，在页面里做。
- 文件选择在 `file-dialog` 特性打开时弹系统的面板，关时页面得到「没有选中」。File System Access 的 `showOpenFilePicker` 一族走同一个面板。
- 右键没有菜单：页面要自己的菜单就处理 `contextmenu` 事件。剪切、拷贝、粘贴与全选走 Edit 菜单和它们的快捷键，View 菜单里有缩放。
- 下载没有目标路径，以失败告终，等它的卡接入。

### 命令行开关

其余开关原样交给 Chromium，客户端自己只认 `--test`。窗口的尺寸、位置与形态由启动脚本的 `open` 决定：`width`、`height`、`min_width`、`min_height`、`max_width`、`max_height`、`x`、`y`、`background`、`mode` 等参数；命令行没有对应的开关。

- `--test`：测试模式，给一个启动脚本。它的 `console` 转到标准输出，页面写到控制台的内容也转到那里，一行一条。文件选择也不弹面板，要弹的内容写进日志，形如 `web0: file chooser, open .png`。

窗口开在当前看不见的空间里（比如前台应用是全屏）时，Chromium 把它当作被遮挡，不出帧。测试模式自己追加 `--disable-backgrounding-occluded-windows` 与 `--disable-renderer-backgrounding`，要截图验证就用它启动；1502 之后走离屏渲染。

测试模式读窗口尺寸要以页面自报的为准。锁屏时系统把桌面上的窗口按 0.9 报告给窗口服务器，还拒绝截取窗口图像，页面里的视口不受影响。

### 启动脚本

客户端把启动脚本当 ES 模块跑在 `Web0Host` 线程上，自己的 isolate，不占 UI 线程，也不与任何窗口的页面共用线程。入口的目录就是站点根，模块从 `app://localhost/` 与 `web0:` 读：静态 `import`、动态 `import()`、相对路径、循环依赖与顶层 await 都能用；`import.meta.url` 是模块的网址。运行时的全局是 `console`、`setTimeout`、`setInterval`、`clearTimeout`、`clearInterval` 与 `queueMicrotask`，没有 DOM、`fetch` 或 `TextEncoder`。

模块的编译结果有磁盘缓存，命中时 V8 直接反序列化字节码，不再解析：

- macOS 的目录是 `~/Library/Caches/web0/host-modules/`，Windows 在本地应用数据下的 `web0/Cache/web0/host-modules/`。文件名由源文件的 SHA-1、V8 版本标记与构建键的 SHA-1 组成；文件头另存原始构建键与源哈希，逐项校验。
- 单个模块的 payload 上限 32 MiB，超过就不读也不写。文件截断、构建不符或 V8 拒绝缓存时回退编译，成功后重写，不改变模块的求值与错误语义。
- 缓存目录第一次使用时在后台清掉 30 天未读的条目与超过一天的临时文件。

入口加 30 个 `app://localhost/` 模块的夹具，同一台机器上空缓存首次启动与命中缓存的墙钟：P50 115.4 ms 对 112.5 ms，P99 136.3 ms 对 116.9 ms。

带 `dev` 特性的构建支持主脚本热重启：往标准输入写一行 `reload`，客户端先编译新入口，编译不过就报错、当前脚本原样保留（`--test` 下报错进标准输出，其余进客户端日志），编译过了当场结束当前脚本（它在界面队列里的调用都已送达，不会落进新脚本），再关掉当前的全部窗口，等窗口关完，在原进程里重建启动脚本的 isolate 并重新执行入口，预热好的渲染器与 GPU 不动；`name`、`loadPlugin` 与 `allow` 按首启重来。改动的模块走编译，没改的命中缓存；重载耗时空载 4–16 ms，机器高负载下二三十毫秒以上。预检到重建之间第二条 `reload` 丢弃；关窗是客户端直接关，不经过页面的 close 询问。生产构建没有这条路径，也不读标准输入；`dev` 同 `macos-private-api` 一样不进构建键，`--features preset-full,jit,dev` 与默认构建共用一个 out 目录。夹具见 `test/client/`。

启动脚本自己就是应用的配置：应用名、插件清单、权限与初始窗口都由它设置，没有第二份配置文件，也没有全局 `web0`；模块一律用 `import` 导入。

- `console.log` 一行写成 `host: <内容>`；`--test` 时进标准输出，否则进客户端日志。
- 入口完成（包括顶层 await）之后，如果没有任何窗口，客户端退出。入口抛错或顶层 await 拒绝时退出码是 1。
- `open({ url, width, height, min_width, min_height, max_width, max_height, x, y, background, show, title, parent, trust, nav, mode, cap_li })` 建一个窗口，返回 Promise，建好后得到窗口句柄；`url` 是相对站点根的路径或一个网址，没写的尺寸、位置与开关取内置缺省值（1024×768，居中，带边框，不全屏）。`background` 是页面下方的颜色，写成 `0xRRGGBBAA`；`show: false` 让窗口先不上屏；`title` 是页面自己给标题之前的标题栏文本；`parent` 是它所属窗口的句柄。`trust` 是 `TRUST_APP`（缺省）或 `TRUST_WEB`，`nav` 是 `NAV_EXTERNAL`（缺省）、`NAV_DENY` 或 `NAV_ALLOW`，`mode` 是 `MODE_*` 预设，`cap_li` 是新窗口的能力名单。
- 启动脚本写 `import { name, loadPlugin, arg_li } from 'web0:app'`：`name(text)` 设应用名，`loadPlugin(name_li)` 加载随包插件，`arg_li` 是入口之后的命令行参数（冻结的数组）。`name` 与 `loadPlugin` 只能在建第一个窗口之前调用，之后抛 `StateError`。
- `allow(origin, name_li)` 追加一条权限与模块导入的规则，只能在建第一个窗口之前调用；写错名字或模式当场抛 `Error`。
- 启动脚本现在能读 `app://` 下的模块、打日志、用定时器、加载插件、声明规则，并 `import { open } from 'web0:window'` 开窗口。

### 窗口与能力

窗口分两类。应用窗口只加载受信任的来源，可以有特权形态；网页窗口加载任意网址，永远是带装饰、不透明、不置顶、不穿透、进任务栏的普通窗口，页面能力为空。

受信任的来源是 `app://localhost` 与 `allow` 规则点到名的来源。应用窗口要加载别的来源，`open` 当场拒绝；`allow(origin, [])` 只给来源窗口、不给权限。

能力是一张封闭的名单，写在 `cap_li` 里：

- `win:read` 读自己的窗口，`win:write` 写自己的窗口，应用页面默认有这两项；
- `win:shape` 改形态，`win:create` 开窗，`win:others` 操作别的窗口，`msg:host` 与主脚本互发消息，`app:lifecycle` 保活与结束进程，都要显式授予。

`cap_li` 不写是应用页面的默认集，写成空列表是什么都不给。名单里有拼错的名字，`open` 拒绝并说明是哪一个。调用者给新窗口的能力不能超出自己持有的范围。

应用窗口的顶层导航离开受信任的来源时，按 `nav` 处置：`external` 取消并交给系统浏览器（`http`、`https`、`mailto`、`tel`），`deny` 只取消，`allow` 放行。网页窗口的主 frame 要导航到应用站点时走同一条判定，默认 `external` 取消，只有显式的 `allow` 放行；`app://localhost` 的响应都带 `X-Frame-Options: SAMEORIGIN`，别的来源不能把它嵌进 iframe。子 frame 不离开窗口，不在名单里的来源只是拿不到注入。`window.open` 不建窗口，返回 `null`；`http(s)` 的外链交给系统浏览器，其余拒绝。

拒绝的形态统一：能力不够的调用抛 `name` 为 `NotAllowed` 的 `Error`，冻结之后再声明规则是 `StateError`，宿主侧同时打一行日志。调用者身份由宿主按 frame token 填，页面侧的内置模块见下。这套模型拦的是网页来源误用窗口与应用能力；单进程没有沙箱，渲染器被攻破就是整个进程被攻破，插件也完全是可信的原生代码。

### 页面里的内置模块

页面（主 frame 与同源子 frame）用 ESM 导入客户端带来的模块，没有全局 `web0`：`typeof web0` 与 `typeof window.web0` 都是 `"undefined"`，模块命名空间与 `__web0Bind` 的对象都是只读的。

- `web0:window` 只在桌面提供，移动端没有窗口。导出名单：`open`、`close`、`show`、`hide`、`move`、`drag`、`bounds`、`boundsSet`、`shapeSet`、`on`、`off`、`self`、`title`、`minimize`、`maximize`、`restore`、`focus`、`set`、`cap`、`MODE_NORMAL`、`MODE_FRAMELESS`、`MODE_TRANSPARENT`、`MODE_TOOL`、`MODE_PET`、`MODE_FULLSCREEN`、`TRUST_APP`、`TRUST_WEB`、`NAV_EXTERNAL`、`NAV_DENY`、`NAV_ALLOW`、`onMsg`、`postHost`、`send`、`onHostMsg`。`open` 要 `win:create`，`close` 到 `focus` 按表里的 `win:write` 与 `win:read` 划分，`shapeSet` 要 `win:shape`（`accept_events: false` 即鼠标穿透），`set` 一次往返改边界、标题与形态开关，带形态开关时还要 `win:shape`，`cap` 与 `MODE_*`/`TRUST_*`/`NAV_*` 是常量，`onMsg`/`postHost`/`send`/`onHostMsg` 是 `msg:host` 的消息通道。没有对应授权时名字照样能导入，值是 `undefined`；窗口一个能力都没有时导入失败。`self` 只属于页面，worker 没有；worker 拿到的是模块级函数。
- 窗口函数的句柄放在第一个参数，`open(opts)` 是唯一例外：`close(win)`、`show(win)`、`hide(win)`、`move(win, x, y)`、`drag(win)`、`boundsSet(win, rect)`、`shapeSet(win, switches)`、`set(win, changes)`、`title(win[, text])`、`on(win, kind_li, cb)`、`minimize(win)`、`maximize(win)`、`restore(win)`、`focus(win)`，主脚本的 `send(win, channel, data?, transfer_li?)` 也一样。页面用同步的 `self()` 取自己的句柄；主脚本没有 `self()`，每个窗口调用都显式传句柄。
- 窗口句柄是不透明对象：`open(opts)` 与 `self()` 得到的句柄没有可读的窗口 id，句柄可以直接传给模块里的函数。`bounds(win)` 得 `{ x, y, width, height }`，`title(win)` 得标题文本，`title(win, text)` 改标题，其余 Promise 结算为 `undefined`；拒绝是 `name` 为 `NotAllowed`、`NoWindow` 或 `Unsupported` 的 `Error`，消息带窗口与原因。`on(win, kind_li, cb)` 订阅 `moved`/`resized`/`focused`/`blurred`/`closed`/`shown`/`hidden`，以及 `ready`（首个文档加载完成）、`title`（新标题在 `event.title`）、`unresponsive`；订阅 `close` 的回调多收一个 `prevent()` 函数，窗口在全部回调执行完（或两秒后）之前被任何一个 `prevent()` 保住。`off(id)` 停掉订阅。
- `cap` 是模块导出的冻结对象，是平台能力表的快照：`move`、`drag`、`transparent`、`on_top`、`ignore_mouse`、`forward_mouse`、`live_shape`、`show_hide` 等。`open` 的 opts 用数值常量：`MODE_NORMAL`、`MODE_FRAMELESS`、`MODE_TRANSPARENT`、`MODE_TOOL`、`MODE_PET`、`MODE_FULLSCREEN`、`TRUST_APP`、`TRUST_WEB`、`NAV_EXTERNAL`、`NAV_DENY`、`NAV_ALLOW`；`mode` 展开成形态开关，写出的开关覆盖预设的位，平台做不了的组合创建时拒绝并点名开关。`show: false` 的窗口由脚本在 `ready` 之后自己 `show`。
- `web0:app` 的导出名单：`arg_li`、`app_dir`、`exe_dir`、`name`、`version`、`keepAlive`、`exit`、`on`、`off`、`loadPlugin`、`allow`、`dir`、`DATA`、`CACHE`、`CONFIG`、`TEMP`。页面与 worker 只见到前五个只读常量（`arg_li` 是冻结数组），生命周期、插件加载与 OS 目录只属于主脚本。
- `app_dir` 是站点根，即入口脚本所在目录；OS 的应用目录用 `dir(kind)`：按应用 `name` 拼装，macOS 上 `DATA` 与 `CONFIG` 在 `~/Library/Application Support/<name>`，`CACHE` 在 `~/Library/Caches/<name>`，`TEMP` 在系统临时目录下的 `<name>`。只算路径，不建目录；kind 是数值常量 `DATA`/`CACHE`/`CONFIG`/`TEMP`，写别的值或不是数字当场抛 `TypeError`。
- 跨源子 frame、fenced frame 与隔离 world 没有内置模块；同源子 frame 用顶层窗口的授权；网页窗口的授权为空，`web0:window` 导入失败。窗口授权是 UI 线程在 main frame 提交前按 frame token 发布的快照，缺失时按无能力处理。
- 保活、`exit` 与主脚本的 `on` 是 1604；`on` 的应用事件有 `before_quit`、`window_all_closed`、`new_window`、`unresponsive`、`error` 与 `open_url`，最后一个是系统递给应用的链接（macOS 用 `open -a <应用> <链接>` 定向投递给本应用），回调拿到链接文本，只有主脚本收得到；启动脚本订阅之前到达的链接不排队，直接丢弃。页面与主脚本互发消息用 `send`/`onMsg`/`postHost`/`onHostMsg`（`msg:host`），已在 `web0:window` 里。值按结构化克隆跨线程；`send(win, channel, data?, transfer_li?)` 与 `postHost(channel, data?, transfer_li?)` 的可选末参是转移列表：元素必须是 `ArrayBuffer`（不可卸下的也拒绝），发送方卸下自己的缓冲（`byteLength` 变 0，视图随之失效），接收方拿到覆盖同一块内存的 `ArrayBuffer`，没有第二次拷贝；非 `ArrayBuffer` 元素抛 `TypeError`，不静默。转移的字节与消息字节合计计入口子上限（`RangeError`）。

### 插件

插件由启动脚本 `import { loadPlugin } from 'web0:app'` 后调 `loadPlugin([...])` 声明，页面按模块导入：

```js
import { add, greet } from 'web0:example';

console.log(add(2, 3));        // 5
console.log(greet('web0'));    // hello, web0
```

`web0:` 后面是插件名。只有启动脚本的 `allow` 规则放行的来源能导入；没有 `allow` 调用时有一条隐式规则：`app://localhost` 能导入全部已加载插件，别的来源得到 403。导入是懒的：页面第一次导入某个插件，才为这个上下文建函数；上下文销毁时清掉函数并通知插件。

插件是原生动态库，导出 C ABI 的 `web0_plugin_main` 登记函数。参数与返回值支持布尔、整数、浮点、字符串、二进制与指针；同步直调，异步函数在页面里返回 Promise。

插件名按 `<可执行文件目录>/plugin/<名字>/libweb0_<名字>.so` 查找，macOS 也找 `.dylib`，Windows 是 `.dll`；写路径时相对入口目录。加载失败、ABI 不符或模块重名只跳过并打日志，客户端照常启动。示例见 `embed/plugin/example/plugin.c`。

### 插件开发台

仓库自带插件的脚手架与构建器，从建工程到热重建两条命令：

```bash
bun script/pluginNew.js demo
cd demo
bun ../script/pluginBuild.js --watch --client '<启动 web0 的命令>'
```

- `pluginNew.js <name>` 从 `template/plugin/` 复制出工程：名字用小写字母、数字与下划线，`window` 与 `app` 是客户端保留的模块名，`--force` 覆盖非空目录。工程是独立 crate，模板带空 `[workspace]`，不并入所在目录的工作区。
- `pluginBuild.js` 编译并把动态库归位到工程的 `out/plugin/<名字>/`，再按编译期导出的元数据生成纯 JS 的 JSDoc 存根 `web0.<名字>.js`，编辑器拿它补全与校验；页面照旧 `import ... from 'web0:<名字>'`。
- `--target <triple>` 交叉构建，`--release` 进发布档，`--module <name>` 换页面里的模块名（给 `window` 这类保留名用），`--no-copy` 只生成存根，`--dry-run` 只打印命令行。
- `--watch` 监听 `src/` 与 `Cargo.toml`，改动后自动重编、更新存根并重启 `--client` 给的客户端；构建失败保留旧客户端，页面停在能跑的版本上。
- 构建目标：macOS 的 aarch64 与 x86_64、Linux 的 x86_64 与 aarch64、Windows 的 x86_64 与 aarch64、Android 的 aarch64 与 x86_64、iOS 真机与模拟器；各平台的交叉工具链由后续卡收口。

SDK 与 ABI 的版本对照见 `web0_plugin` 的文档。

