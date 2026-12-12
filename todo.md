# web0 交接待办

写给接手的 AI。本文只留当前状态、待办与接手必须知道的事；已完成的历史看 `git log`、`issue/done/` 与各卡。

## 0. 接手须知

- 仓库在 `/Users/z/git/ui/web0`（原 `blink_webview`），远端 `git@atomgit.com:net3/web0.git`；当前分支 `dev`，写本文时 HEAD `4eabcf3`。本会话的改动已逐卡提交并推送到 `origin/dev`；接手时以 `git log`/`git status` 为准，可能有别的文档进程在改 README。
- 先读 `AGENTS.md`、`issue/index.md`、`issue/todo/README.md`。`issue/` 是设计的唯一来源；卡片状态目录是 `todo`、`ing`、`done`、`reviewed`，`done` 是做完等人审，`reviewed` 才是审查过。
- `engine/src` 相对上游 tag 只差 19 条补丁（`bun patch.js --check`）；里面的软链是 `engine/src/web0 -> ../../embed`，改 `embed/` 就是改构建输入。
- 构建键 `161.0.8207.0-aarch64-apple-darwin-9b9d4e316b28`；客户端在 `engine/out/<构建键>/web0.app`，目前只有 macOS 目标。
- 工作方式（用户 2026-12-12 的指令）：主代理只拆分、调度与甄别，开发和只读审查交子代理；每完成一张卡就提交并推送；性能优先，不做向下兼容，清死代码与不必要的回退，禁防御式编程。
- 认领卡片：从 `issue/todo/` 挑前置已归档的（卡片直接放在状态目录下，文件名为 `PPMM_主题.md`），移到 `issue/ing/`，同步 `issue/todo/README.md` 的计数。做完移 `issue/done/` 并同步计数；三个校验 0 错误才算归档：

  ```sh
  bun tool/issuePlanCheck.js && bun tool/issueRefCheck.js && bun tool/featureMatrixCheck.js
  ```

环境与流程的坑，都是踩出来的：

- 构建只跑 `bun script/build.js`（可跟 `web0:web0 web0:web0_plugin_host_test` 这类 ninja 目标）；先干跑看键：`bun script/build.js --dry-run`。多个会话/代理同时构建用 `/tmp/web0_build.lock` 串行，脚本自身不加锁。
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

- 最近的按卡提交：`00fe267` 基线、`6e9505b` 1507、`173c8ea` 1306、`d1b052f` 审查成卡、`45b7007` 0311、`11bf811` 0209、`70ab4c4` 0312、`69d0cb6` 快整数测试、`ff1e1c2` 1610、`edf1c0b`/`2b3e057`/`c97e3e1` 1307 归档与计数（`edf1c0b` 是另一个进程代为提交，消息为 `.`）、`d090dc4` sysinfo 回归、`53cd2ac` 文档同步与 todo 重写、`8602d1a` clippy 收口、`a691782` 删除命令行窗口参数、`5d338e8` 1609、`4eabcf3` 托盘所有权修复。
- 入口只有主脚本 `.js`/`.mjs`；入口目录就是 `app://localhost/` 的根。主脚本的 `web0:window`、`web0:app` 已能 ESM 导入，页面与 worker 的内置模块在 1603 接上；没有全局 `web0`，没有 `client.json`/`--config`/`web0_conf`。
- 本会话完成：1303 的消息通道两端（页面 `postHost`、主脚本 `send`/`onHostMsg`）；1605 事件按状态通道合并、4096 条在途上限，数字进 `issue/baseline_mac.md` 的「运行期性能（1605）」；1306 桌面宠物 `app/pet`（设置页、拖拽、透传、消息、`keepAlive`）；1304、1604、1605、1303、0307、0310、1609 在 `done`；六张修订卡 0108/0209/0311/0312/1307/1507 全部落地并在 `done`；二批只读审查意见甄别成卡 1610 并落地。
- 1609 已落地并归档：`ModuleLoader` 对非内置 `web0:<name>` 合成插件模块，主脚本用 `kHost` `PluginContext` + 白名单，runtime Stop 注销；host_test 4/4、host 108、v8 42×3、client 8/8，端到端 `create`/`iconSet`/`menuSet`/`onClick`/`rm` 全标记通过。托盘 crate 的原生对象所有权缺陷（`menuSet` 悬垂弱引用、`rm` 过度释放）已修：registry 持有 `Retained`，多图标压力用例通过。
- `issue` 现状：`bun tool/issuePlanCheck.js` 105 卡 0 错误；P02 9/9、P03 12/12 在 `done` 待审，P13 6 张在 `done` + 1306 在 `ing`，P16 10/10 在 `done`。
- 测试现状：`./test.sh` 全绿（bun 119 + cargo 260）；0311 删除 `from_error` 导致的 `web0_app_sysinfo` 编译回归已修并提交（`d090dc4`）。三个 issue 校验 0 错误。

## 2. 待办（按顺序）

1. **1306 收尾**（`issue/done/1306_demo_pet.md`）：演示核心已完成；托盘菜单要接进 `app/pet`（1609 已通），再补两页 `BroadcastChannel`、Worker 重计算示例；保活 ABI 拍板后接托盘图标。托盘真机图标、全屏/半透明属人工验收，别在无人值守时开全屏。
2. **待用户拍板**：托盘保活 ABI 入口（1307 第 26 条，按 1302 的版本化规则追加宿主表项，托盘在 `icon_new`/`icon_rm`/`sweep` 调用）；`app://` 安全姿态（1307 第 27 条 (a)，网页窗口主 frame 是否按离开应用来源拦下）。拍板前不动 ABI、不收紧 `security.cc`/`browser_client.cc` 的这一处。
3. **`unresponsive` 夹具**：Chromium 只在输入事件等不到 ack 时判定，纯 `--test` 没有输入，20 秒后以 `host: FAIL:no unresponsive event` 退出 1。要验得加 0204 的合成鼠标事件，或改写夹具；否则留给人工。
4. **其它工期卡**：P04–P12、P14/P15 的剩余需要别的平台/工具链或全量重编引擎，本机未做；接手前先看 `issue/todo/README.md` 的计划表与卡上的前置。

## 3. 已经定下的设计（不要再改）

- 入口只能是主脚本，页面不是入口；站点根是入口文件所在目录。页面入口、`client.json`、`--config`、`web0_conf` 都不要加回来。
- 用 `import`，不挂全局：不写 `globalThis.web0`，也不写 `window.web0`。API 名不用英文复数；列表参数/返回值以 `_li` 结尾（`arg_li`、`plugin_li`、`name_li`）。
- 权限规则由 `allow(origin, name_li)` 建立，第一次建窗前编译成只读快照；隐式规则是 `app://localhost` → `plugin:*`。`allow('*')` 只给权限与模块导入，不给特权窗口形态；只有 `app://localhost` 能进透明、置顶、无边框或全屏。
- 窗口形态、透明、置顶、穿透、移动都由显式调用决定；透明不等于透传，透传统一走 `open`/`shapeSet` 的 `accept_events` 与 `forward_mouse`（`ignoreMouse` 已撤）。拖拽用 pointer 事件加 `move(x, y, win?)`，不用 `-webkit-app-region`。
- `web0:window` 的参数序以实现为准：`move(x, y, win?)`、`boundsSet(opts, win?)`、`shapeSet(opts, win?)`、`on(kinds, cb, win?)`；`win` 省略时是自己窗口。`cap` 是冻结的能力快照对象，不是函数。
- 性能规则：移动/尺寸/焦点/显隐/标题按状态通道合并，每个 JS 线程每窗口每通道至多一条在途；另有 4096 条在途总量上限，超了丢最旧的可合并事件；顺序类事件（`ready`、`close`、`closed`、`unresponsive`）不合并、不丢。应用代码不上 UI 线程。
- 界面层按层拆，不按平台拆：判定在 `embed/rust/`，接 `//content` 在 `embed/client/`，平台代码在 `embed/platform/<平台>/` 由 GN 选文件，`embed/client/` 不写平台的条件编译。GN 里的 Rust 只能用 `engine/src/third_party/rust/` 已有的 crate（没有 `objc2`、`jni`、`gtk`），所以界面代码只能是 C++、ObjC 或 Java。右键菜单、JS 对话框、查找不做界面：`ShouldSuppressDialogs` 回真，不实现 `GetWebContentsViewDelegate` 就没有菜单。

## 4. 已知遗留与坑

- 1306 的托盘菜单还没接进演示；保活 ABI 未拍板前，托盘图标不作为保活来源（`keepAlive(true)` 已能保活）。
- `name` 只改窗口标题缺省值与菜单栏；`navigator.userAgent` 的 `web0/0.1.0` 在渲染器预热时已定，启动脚本改不到，换 UA 用 `--user-agent`。
- 插件登记表只在 browser 进程加载，当前单进程可用；多进程布局要各 renderer 有只读表。
- 客户端还不认 `--remote-debugging-port`：`//content` 里远程调试服务要嵌入方自己启动，归 1501。
- 只有 `app://localhost` 能进特权形态；错误页按窗口记下的 URL 放行，别的 `data:` 不放行。
- `unresponsive` 的 `--test` 限制见待办第 3 条；托盘真机图标、全屏/半透明只能人工验收。
- `FastIntegerRangesLikeTheSlowEntry` 已修稳：`v8_test` 先驱动到快入口命中，不再偶发走慢入口。

## 5. 接手命令

```sh
./test.sh
./sh/clippy.sh
engine/src/buildtools/mac/gn check engine/out/161.0.8207.0-aarch64-apple-darwin-9b9d4e316b28 //web0:web0_client
bun patch.js --check
bun tool/issuePlanCheck.js && bun tool/issueRefCheck.js && bun tool/featureMatrixCheck.js
bun script/build.js --dry-run      # 看构建键与 ninja 命令
bun script/build.js                # 客户端不跑时
bun x mdt                          # 仓库根与每个 crate 目录各一次
```
