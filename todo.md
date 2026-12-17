# web0 交接待办

写给接手的 AI。本文只留当前状态、待办与接手必须知道的事；已完成的历史看 `git log`、`issue/done/` 与各卡。

## 0. 接手须知

- 仓库在 `/Users/z/git/ui/web0`（原 `blink_webview`），远端 `git@atomgit.com:net3/web0.git`；开发分支是 `main`（2026-12-16 起：`dev` 以取 `dev` 树的合并提交 `b9f38d2` 并入 `main` 后删除，直接在 `main` 上提交并推送到 `origin/main`），不再另开长期分支。接手时以 `git log`/`git status` 为准，可能有别的文档进程在改 README。
- 先读 `AGENTS.md`、`issue/index.md`、`issue/todo/README.md`。`issue/` 是设计的唯一来源；卡片状态目录是 `todo`、`ing`、`done`、`reviewed`，`done` 是做完等人审，`reviewed` 才是审查过。
- `engine/src` 相对上游 tag 只差 25 条补丁（`bun patch.js --check`）；里面的软链是 `engine/src/web0 -> ../../embed`，改 `embed/` 就是改构建输入。
- 构建键 `160.0.8195.35-aarch64-apple-darwin-9b9d4e316b28`；客户端在 `engine/out/<构建键>/web0.app`，目前只有 macOS 目标。引擎树在 `160.0.8195.35`（stable；2026-12-16 从 `161.0.8207.0` 换过来）。上游唯一的断点是 `ui::SelectFileDialogFactory::RegisterAsDefault`（161 才有），160 上用 `ui::SelectFileDialog::SetFactory`（`embed/client/file_dialog.cc`）；`root_auditor_mac` 那块补丁只在 161 的树里有，已删。差链路上换 tag 的手工步骤、CIPD 后补、手动跑 ninja 的环境变量见第 4 节。
- 工作方式（用户 2026-12-12 的指令）：主代理只拆分、调度与甄别，开发和只读审查交子代理；每完成一张卡就提交并推送；性能优先，不做向下兼容，清死代码与不必要的回退，禁防御式编程。
- 认领卡片：从 `issue/todo/` 挑前置已归档的（卡片直接放在状态目录下，文件名为 `PPMM_主题.md`），移到 `issue/ing/`，同步 `issue/todo/README.md` 的计数。做完移 `issue/done/` 并同步计数；三个校验 0 错误才算归档：

  ```sh
  bun tool/issuePlanCheck.js && bun tool/issueRefCheck.js && bun tool/featureMatrixCheck.js
  ```

环境与流程的坑，都是踩出来的：

- 构建只跑 `bun script/build.js`（可跟 `web0:web0 web0:web0_plugin_host_test` 这类 ninja 目标）；先干跑看键：`bun script/build.js --dry-run`。多个会话/代理同时构建用 `/tmp/web0_build.lock` 串行，脚本自身不加锁。
- 引擎三形态（1401）：可执行目标 `web0:web0` 直接链接 `web0_client`；`web0:web0_engine`（dylib，只导出 `web0_engine_run` 与 `web0_engine_version`）、`web0:web0_engine_static` 与合并、两个宿主是按需目标，默认构建不碰：`bun script/build.js web0:web0_engine web0:web0_engine_static web0:web0_engine_host_dylib web0:web0_engine_host_static`。两个宿主用 `embed/test/host_dylib.sh <out_dir>`、`embed/test/host_static.sh <out_dir>` 跑；交付归档 `libweb0_engine_static.a` 旁边是 `link_flag.json`（链接标志与静态插件的 Rust 配方）。`#[plugin]` 无条件多导出 `web0_plugin_static_<名>`，插件 crate 不声明任何特性。
- `bun script/build.js` 核对参数靠 `gn gen` 自己的警告（2515，不再多跑一次 `gn args --list`）：警告在 stdout、退出码 0，脚本把它变成退出码 5；`gn gen` 一次只报一个未声明参数，修掉再跑才报下一个。
- ninja 只用 `engine/src/third_party/ninja/ninja`；`third_party/depot_tools/ninja` 是包装脚本，会回退到 PATH，两版 `.ninja_log` 格式不同，混用触发全量重编。已有代理误用系统 ninja 重置了 `engine/out` 的 `.ninja_log`，下一次用仓库 ninja 的全量构建约 18k 边，属已知副作用。
- 构建时不动 `engine/src` 与 `embed/`；客户端在跑时不构建（构建会替换包里的可执行文件）。一次只跑一个客户端，`osascript … quit` 只送其中一个；启动客户端的脚本不要接管道，客户端继承写端，管道要等它退出。每个用例都写收尾，动手前先 `ps -axo pid,command | grep web0.app/Contents/MacOS/web0` 看有没有遗留。
- 结束客户端：`osascript -e 'tell application id "org.web0.client" to quit'`。它报 -128 是 0202 的有意结果，进程照常退出。界面脚本没有辅助功能权限，点关闭只能人工。
- 不激活前台，不抓全屏。只看客户端窗口时按窗口号截：用 CGWindowList 按应用名 `web0`、宽度大于 300 点找编号，再 `screencapture -x -l <编号> <文件>`。`toggleFullScreen:` 会激活应用；前台应用全屏时新窗口被当作遮挡，Chromium 节流到不出帧，自动化加 `--disable-backgrounding-occluded-windows --disable-renderer-backgrounding`。
- 测试只走 `./test.sh`。它跑 `bun test --path-ignore-patterns='engine/**'` 与 `cargo nextest`；`bun test <目录>` 是子串匹配，会把 `engine/` 里 Chromium 的测试扫进来。
- 定位代码先 `./search.sh "<符号>"`，它不索引 `engine/src`，那里直接 grep；`/tmp/electron-src` 是只读参考，搜索不到就 grep。
- 不在仓库根跑 `bun fmt`，会把 `engine/src` 一起格式化。提交钩子依次跑 `cargo +nightly fmt --check`、`bun fmt --staged --write`、`codegraph sync`，末尾还有 `git add -u`：按卡拆提交用 `git commit --no-verify`，再手动做前三步；跨卡文件（如计数表）用 `git hash-object -w` + `git update-index --cacheinfo` 暂存只含本卡的版本。
- 本机 `cargo` 是 kache 垫片，`./sh/clippy.sh --fix` 偶发挂死（包装器停在 `recvfrom`，没有 rustc 子进程）。结束它，把 shims 从 PATH 摘掉再跑，别动 kache 守护进程：

  ```sh
  PATH=$(echo "$PATH" | tr ':' '\n' | grep -v kache/shims | paste -sd: -) ./sh/clippy.sh
  ```

- 后台命令先存退出码再 tail，否则失败会被报成 0：`cmd > 日志 2>&1; code=$?; tail -20 日志; exit $code`。`Write` 整个重写脚本后看可执行位；zsh 的 `set -- $var` 不按空格分词。
- 测试脚本里等子进程用 `wait <pid>`；不带参数的 `wait` 会把被测的客户端也等上。批量脚本先确认每个用例都有收尾，也不要把会留下客户端的脚本接进管道。
- 锁屏时窗口服务器把桌面窗口按 0.9 报告，并拒绝截取窗口图像；判断锁屏读 `CGSessionCopyCurrentDictionary` 的 `CGSSessionScreenIsLocked`，量窗口尺寸用 `--test` 页面自报的 `innerWidth`、`outerWidth`。测试窗口可能出现在用户正在看的桌面上，用例越短越好。
- 特性关闭的构建：用 `cp -Rc` 克隆默认输出目录到 `engine/out/<build_key>/`（键由 `bun script/build.js --features <列表> --dry-run` 给出），再增量编。`BUILDFLAG(X) && …` 写在一个条件里会报 `-Wunreachable-code`，要写成 `#if BUILDFLAG(X)`；关特性的构建要另编一次看。
- `std::string_view` 不能指向 `base::UTF16ToUTF8` 这类返回临时 `std::string` 的结果，clang 的 `-Wdangling-gsl` 是真问题。Rust 侧 `Rule.allow_li` 借着名单的 `Vec`，不能边 `push` 边存切片（E0502）；`mojo::StructPtr::back()` 返回指针，要解引用才能绑定引用。
- 调试器：`lldb --batch --wait-for -n web0 -s <命令文件>` 在启动时停下；`sample <pid> <秒> <毫秒间隔> -mayDie -file <文件>` 采全部线程。应用不在前台时 `[NSApp keyWindow]` 是 nil，`makeKeyWindow` 改不了；表达式里给接收者写明类型，返回值不带类型。
- 用 `CGEvent.postToPid` 投按键：应用不在前台时被丢弃；这台机器选中的输入法是搜狗拼音，自带的键盘布局把 `u i o p` 映射到数字，按美式键码投键要给事件附上字符。
- 只有真面板才走得到的代码（文件对话框对 `accept` 的解析）在测试模式跑不到：临时加日志、重建、在 `--test` 下点一遍，验完删日志再重建；别为此开真的面板。
- 子代理审查写明只读、不构建、不碰测试目录；它在跑的时候不改它正在看的文件；不要派它再开子代理。
- GN 的 action 读不了 gn 自己写的 ninja 文件（声明不成 `inputs`），要依赖它就用 `depfile`（1401 的两个动作是先例）。GN 写出的边只有 `depfile = …` 没有 `deps = gcc`，ninja 不把这类依赖记进依赖表（`ninja -t deps` 查不到），每次扫描重读 depfile——验证用行为（干跑看动作重不重跑），别看依赖表。Python 脚本的编译检查用 `python3 -c 'compile(...)'`，别用会留 `__pycache__` 的方式。
- 另一个项目（`~/rs/any/anydb`）的测试构建会把本机负载顶到几十，我们的构建随之慢好几倍：慢不等于挂死，先看进程；耗时的数字要注明当时有外部负载。

开发流程（接手就照这个走，开发与审查都开子代理）：

1. 先读 `./skill/rust.md`，写脚本再读 `./skill/js.md`；代码注释英文，回复中文。
2. 认领卡：卡里的「待核实」在写代码之前清掉；调研子代理按卡读上游源码，把钩子名、行号、默认行为写成结论。
3. 写代码：判定放 `embed/rust/`，接 `//content` 的放 `embed/client/`，平台代码一个平台一个目录由 GN 选文件。
4. 构建：客户端不在跑时构建；`gn check` 看头文件依赖，`check_includes_strict` 会要你去加对应的直接依赖。
5. 测试：先 `./test.sh`，再端到端。端到端只给 `--test` 一个启动脚本；脚本自己 `import { open } from 'web0:window'` 开窗，页面写到控制台的东西转成标准输出再断言。不激活前台、不抓全屏，测试窗口可能就开在用户眼前，用例越短越好。
6. 审查：只读子代理按规范给问题（文件与行号、为什么、怎么改），不要泛泛的总结；按结果改，重建复测，`./test.sh` 与 `./sh/clippy.sh` 再跑一遍。
7. 文档：读 `./skill/doc.md`，只跑 `bun x mdt`（仓库根与每个 crate 目录各一次），不跑 `i18n-site`。先改 crate 的 `i18n/zh/README.md` 再生成 `README.md`；根 README 同样先改中文再生成。卡片按实际实现修订，别留计划时的口径。
8. 归档：移卡、同步链接与计数，三个校验 0 错误；提交并推送。收尾不留客户端、调试器、后台服务，测试用的本地服务用完就停。

## 1. 当前状态

- 最近的按卡提交：`55c3e76` 2509（ABI 收口，`0x0001000C`）、`e6ac9d1` 2515（gnVerify 读 gn gen 自己的警告）、`b8f64c5` 1401（引擎三形态：dylib、静态归档与可执行共用 `web0_engine_run`）、`7d441fb` 1205（差链路同步收进脚本）、`1e90173` 2508（SDK 宿主表归一化）、`dda0565` 2516（patch 引擎收口）、`ecc3bd2` 2510（SDK 侧 wake 表分片）、`a042702`/`8dd50d2` 2514（icon Logo 单趟直渲）、`bfae677`/`32a7e1e` 2511（plugin_test_host 按职责拆分）、`f6da906` 2513（sysinfo 采样按需求刷新）、`d6fe7a1` 2512（sysinfo 调度器虚拟时钟）、`18b04e1` 内核换到 stable 160.0.8195.35、`1cf89e3` 同步与升级脚本 `--remote`、`3136779` 2005、`56453d4` 第三轮深度 review 拆出 P25；此前 `faa305f` 卡片甄别、`1a3870c` 2003、`97c01fc` 1901、`3dc8acf` 2001、`cdbb32c` 2201/2202。更早的 1303/1604/1605/1609/1306 消息通道、事件合并、托盘与宠物演示都在 `done`，细节看各卡与 `git log`。
- 入口只有主脚本 `.js`/`.mjs`；入口目录就是 `app://localhost/` 的根。主脚本的 `web0:window`、`web0:app` 已能 ESM 导入，页面与 worker 的内置模块在 1603 接上；没有全局 `web0`，没有 `client.json`/`--config`/`web0_conf`。
- 1609 已落地并归档：`ModuleLoader` 对非内置 `web0:<name>` 合成插件模块，主脚本用 `kHost` `PluginContext` + 白名单，runtime Stop 注销；托盘 crate 的原生对象所有权缺陷（`menuSet` 悬垂弱引用、`rm` 过度释放）已修，registry 持有 `Retained`，多图标压力用例通过。
- `issue` 现状：`bun tool/issuePlanCheck.js` 167 卡 25 工期 0 错误；`todo` 57、`ing` 0、`done` 107、`reviewed` 5。待开发的分布：P04 剩 2、P05–P07 全待（4/11/6）、P08 剩 2、P09–P11 全待（3/4/4）、P12 剩 3、P14 剩 3、P15 剩 3、P20 剩 1、P25 剩 9，其余工期的卡都在 `done`。
- 本轮完成（P17 之后）：P17 9/9、P18 8/8、P19 1901、P20 的 2001/2007–2010/2003/2006/2002、P21 4 张（2104 收官）、P22 2 张、P23 4 张、P24 4 张（2404 收官）。要点：窗口 ask/消息通道/订阅收成单一状态机与 `window_op`，ABI 删掉兼容分支，热路径容器全部扁平化；宿主模块 V8 code cache（P50 115.4→112.5 ms，P99 136.3→116.9 ms，31 模块二次启动 100% 命中）；`TRUST_WEB → app://` 导航收紧（NavPolicy + `X-Frame-Options` + loader fail-closed）与宿主 keepAlive ABI（`0x0001000B`，托盘持有 `KeepAliveGuard`，pet 不再用 `keepAlive(true)`）；2006 收口内置/官方插件边界并补 `web0:app` 的 `dir(kind)` 与 macOS `open_url`（OS 目录解析下沉 `embed/platform/`）；2104 采样器零阻塞 + O(N) Top-K、icon 交集合成 + `thread::scope` 并行（金标 32 文件逐字节一致，金标生成 29.5s→15.6s）；1401 引擎三形态：dylib / 静态归档 / 可执行共用 `web0_engine_run`，静态插件表与无条件导出的 `web0_plugin_static_<名>`，交付归档并入 198 个 rlib（29918 个成员、2.4 GB），静态插件用引擎自带工具链编成 rlib，配方在 `link_flag.json`，客户端保持直链、交付归档是按需目标。2509 ABI 收口：`ui_post` 去掉 caller 往返，`buf_live_alive` 从宿主表删除，ABI 升到 `0x0001000C`，宿主表现在 48 项。2505 HostService：六张表与授权表换 `absl::flat_hash_map`，页面路由靠 `page_li_`（一个 frame token 对一组按注册顺序的上下文 id，取最早且活着的）、宿主路由是单个 `host_id_`，每条消息取锁 5→3、线性扫描归零，`TakeReadyCalls` 让每次 drain 取锁 N+1→1。
- 测试现状（2026-12-17，160 的构建）：`./test.sh` 全绿（bun 169 + cargo 341）；本机 `~/.cargo/config.toml` 的 `rustc-wrapper = "kache"` 会让 `web0_plugin_derive` 的 trybuild 用例超时、甚至拿到别的 fixture 的编译结果，绕开它跑 `RUSTC_WRAPPER= ./test.sh`；C++ 测试目标在 `engine/out/<构建键>/` 下直接跑（`./test.sh` 覆盖不到）：`web0_client_test` 12/12、`web0_host_test` 22/22、`web0_plugin_host_test` 143/143（1401 加了四个静态表用例，2505 加了四个路由与批量取调用用例）、`web0_plugin_v8_test` 34/34（v8_test 的存量失败 `ChannelClosedAfterContextClose` 由 2404 修掉）；客户端夹具要 dev 构建，`reload`、`bad_entry`、`interrupt_entry`、`mem`、`mem_nowin` 全过；`./sh/clippy.sh` 0；`gn check` OK；`bun patch.js --check` 25/25；`builtinDoc --check` ok；三个 issue 校验 0 错误。

## 2. 待办（按顺序）

1. **P20 剩余两张（2026-12-13 第二轮后）**：2006/2104/2002 已归档，2404（v8_test 通道关闭文案对齐）已立案归档；2005 已拆定客户端侧范围（`web0_dev` 编译期开关 + `ReloadHostScript` + stdin 行协议触发，文件监听与 `web0 dev` 编排归 1407）待认领；1401 引擎三形态已归档，1405（脚手架的引擎供给）可以开工，2004 等 1405；2006 的导出级 cap 示范另立卡待设计定稿。设计细节见各卡末尾的「甄别记录」。
2. **平台与工具链卡**：P04–P12、P14/P15 的剩余需要其他平台、全量重编引擎或 Docker/zigbuild，本机未做；动手前先看卡上前置与计划表。
3. **`unresponsive` 夹具**：Chromium 只在输入事件等不到 ack 时判定，纯 `--test` 没有输入，20 秒后以 `host: FAIL:no unresponsive event` 退出 1。要验得加 0204 的合成鼠标事件，或留给人工。
4. **人工验收**：托盘真机图标、全屏/半透明；托盘保活下的进程级退出（关窗不退、rm 后恢复退出）没有 GUI 驱动，集成测试只覆盖到宿主计数与全局状态边沿。

## 3. 已经定下的设计（不要再改）

- 入口只能是主脚本，页面不是入口；站点根是入口文件所在目录。页面入口、`client.json`、`--config`、`web0_conf` 都不要加回来。
- 用 `import`，不挂全局：不写 `globalThis.web0`，也不写 `window.web0`。API 名不用英文复数；列表参数/返回值以 `_li` 结尾（`arg_li`、`plugin_li`、`name_li`）。
- 权限规则由 `allow(origin, name_li)` 建立，第一次建窗前编译成只读快照；隐式规则是 `app://localhost` → `plugin:*`。`allow('*')` 只给权限与模块导入，不给特权窗口形态；只有 `app://localhost` 能进透明、置顶、无边框或全屏。
- 窗口形态、透明、置顶、穿透、移动都由显式调用决定；透明不等于透传，透传统一走 `open`/`shapeSet` 的 `accept_events` 与 `forward_mouse`（`ignoreMouse` 已撤）。拖拽用 pointer 事件加 `move(x, y, win?)`，不用 `-webkit-app-region`。
- `web0:window` 的参数序以实现为准：`move(x, y, win?)`、`boundsSet(opts, win?)`、`shapeSet(opts, win?)`、`on(kinds, cb, win?)`；`win` 省略时是自己窗口。`cap` 是冻结的能力快照对象，不是函数。
- 性能规则：移动/尺寸/焦点/显隐/标题按状态通道合并，每个 JS 线程每窗口每通道至多一条在途；另有 4096 条在途总量上限，超了丢最旧的可合并事件；顺序类事件（`ready`、`close`、`closed`、`unresponsive`）不合并、不丢。应用代码不上 UI 线程。
- 界面层按层拆，不按平台拆：判定在 `embed/rust/`，接 `//content` 在 `embed/client/`，平台代码在 `embed/platform/<平台>/` 由 GN 选文件，`embed/client/` 不写平台的条件编译。GN 里的 Rust 只能用 `engine/src/third_party/rust/` 已有的 crate（没有 `objc2`、`jni`、`gtk`），所以界面代码只能是 C++、ObjC 或 Java。右键菜单、JS 对话框、查找不做界面：`ShouldSuppressDialogs` 回真，不实现 `GetWebContentsViewDelegate` 就没有菜单。

## 4. 已知遗留与坑

- 1306 的托盘菜单已接进演示；2003 后托盘图标自身持有保活，`keepAlive(true)` 仍可由主脚本显式使用。
- `name` 只改窗口标题缺省值与菜单栏；`navigator.userAgent` 的 `web0/0.1.0` 在渲染器预热时已定，启动脚本改不到，换 UA 用 `--user-agent`。
- 插件登记表只在 browser 进程加载，当前单进程可用；多进程布局要各 renderer 有只读表。
- 客户端还不认 `--remote-debugging-port`：`//content` 里远程调试服务要嵌入方自己启动，归 1501。
- 只有 `app://localhost` 能进特权形态；错误页按窗口记下的 URL 放行，别的 `data:` 不放行。
- `unresponsive` 的 `--test` 限制见待办第 3 条；托盘真机图标、全屏/半透明只能人工验收。
- `FastIntegerRangesLikeTheSlowEntry` 已修稳：`v8_test` 先驱动到快入口命中，不再偶发走慢入口。
- 差链路换 tag（1205 已收进脚本）：`bun script/chromiumBump.js --sync --tag <ver> --skip-cipd`，先加 `--dry-run` 看预取清单与每一步的命令。同步在取出 tag 之后、`gclient sync` 之前按 DEPS 逐仓预取（条件按 gclient 自己的口径求值，`engine/.gclient` 定目标平台），缺的版本先浅取、整包传不完就分批，GCS 对象断点续传后交给 gclient 校验解包；`--skip-cipd` 把 CIPD 留给下一次正常同步。2026-12-16 那次是手工走完的（当时脚本连续 5 次失败），做法与取舍见 `issue/done/1205_sync_over_a_poor_link.md`。新脚本还没有在差链路上实测过，下一次换 tag 时对着日志核。
- CIPD 有 5 组包还停在 161 的版本（updater、enterprise_companion、variations 测试数据、turbine、goldctl）：手工同步跳过了 CIPD，它们都不是 web0 的构建输入。网络好时跑一次 `bun script/chromiumSync.js` 补齐。
- 手动跑 ninja 要 `env -u GOROOT -u GOTOOLCHAIN`：shell 的 `GOROOT` 指向 go 1.27.4，Dawn 的 tint 生成器会报 go 版本不匹配。`bun script/build.js` 已剔除这两个变量。

## 5. 接手命令

```sh
./test.sh
./sh/clippy.sh
(cd engine/src && buildtools/mac/gn check ../out/160.0.8195.35-aarch64-apple-darwin-9b9d4e316b28 //web0:web0_client)
bun patch.js --check
bun tool/issuePlanCheck.js && bun tool/issueRefCheck.js && bun tool/featureMatrixCheck.js
bun script/build.js --dry-run      # 看构建键与 ninja 命令
bun script/build.js                # 客户端不跑时
bun x mdt                          # 仓库根与每个 crate 目录各一次
```
