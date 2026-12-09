# web0 交接待办

写给接手的 AI。本文按 2026-12-09 的最后已知状态写，之后的变化以 `git status` 和 `git log` 为准。全部做完可以删掉本文件。

## 0. 接手须知

- 仓库在 `/Users/z/git/ui/web0`，原名 `blink_webview`，不要再用旧路径。AtomGit 项目是 `net3/web0`，远端 `git@atomgit.com:net3/web0.git`，分支 `main`。
- 先读 `AGENTS.md`、`issue/index.md`、`issue/todo/README.md`。架构、已核实的不成立假设、卡片格式都在里面；卡片格式的判定逻辑在 `tool/lib/issueCard.js` 与 `tool/lib/planCheck.js`。
- `main` 与 `origin/main` 都在 `b21b8e9`，是用户 2026-12-09 00:07 的提交：0201、0202 的主体、0301、0107、1402、1403、1505 的第一段和重规划的文档都在里面。之后的改动提交在分支 `dev` 上，没有推送，`main` 还停在 `b21b8e9`。三个提交按卡切：1503 的 `web0_cdp`；0202 审查后的补齐与归档加 0203（两张卡改的是同一批函数，拆不开）；P16 的规划文档。要并回 `main` 是一次快进：`git checkout main && git merge --ff-only dev`，等用户开口。
- 卡片的状态目录是 `todo`、`ing`、`done`、`reviewed`：`done` 是做完等人审查，`reviewed` 是审查过的。`issue/todo/README.md` 的计数表由 `bun tool/issuePlanCheck.js` 核对。
- `engine/src` 相对上游 tag 只差 18 条补丁（`bun patch.js --check`），里面的软链是 `engine/src/web0 -> ../../embed`。

除 `AGENTS.md` 之外必须守的规矩，都是踩出来的：

- 文档只跑 `bun x mdt`，仓库根和每个 crate 目录各跑一次，生成 `README.md`。不跑 `i18n-site`。
- 不在仓库根跑 `bun fmt`，它会把 `engine/src` 也格式化。提交钩子会跑 `bun fmt --staged --write`，手动格式化也用这一条，或者只点名要格式化的文件。
- ninja 构建在跑的时候不改 `engine/src`，也不改 `embed/`。构建只用 `bun script/build.js`。构建会替换包里的可执行文件，客户端在跑测试的时候不构建。
- 构建只用 `engine/src/third_party/ninja/ninja`。`third_party/depot_tools/ninja` 是包装脚本，会回退到 PATH 上的版本，两版的 `.ninja_log` 格式不同，混用会触发全量重编。
- 测试只走 `./test.sh`。`bun test` 带目录参数是子串匹配，会把 `engine/` 里 Chromium 自带的测试扫进来；自己点名目录时必须带 `--path-ignore-patterns='engine/**'`，`bun test patch` 这样也不行。
- 定位代码先 `./search.sh "<符号>"`，它不索引 `engine/src`，那里直接 grep。
- 代码注释英文，回复中文。只有用户要求时才提交和推送。
- 不要抓全屏截图，用户在用这台机器。要看客户端的窗口，按窗口编号抓：`screencapture -x -l <编号> <文件>`，编号用 CGWindowList 按应用名 `web0` 取，按「宽度大于 300 点」找窗口，不把尺寸写死。
- 前台应用全屏时，新起的窗口开在桌面上，不在可见的空间里，系统把它当作遮挡，Chromium 就节流到不出帧。自动化验证带上 `--disable-backgrounding-occluded-windows --disable-renderer-backgrounding`。
- 结束客户端用 `osascript -e 'tell application id "org.web0.client" to quit'`，它会报 -128「用户已取消」，这是 0202 有意的结果，进程照常退出。界面脚本（System Events）在这台机器上没有辅助功能权限，点关闭按钮只能人工做。
- 测试脚本里等子进程用 `wait <pid>`。不带参数的 `wait` 会把被测的客户端自己也等上，0202 因此有一个客户端空跑了一百多分钟。
- 调试器挂得上客户端：`lldb --batch --wait-for -n web0 -s <命令文件>` 在进程启动时停下；`sample <pid> <秒> <毫秒间隔> -mayDie -file <文件>` 采全部线程的调用栈，空闲的线程每个采样点都记，要看的是栈顶不在等待类系统调用上的那几个。AppKit 没有调试符号，读参数先 `expr -l objc -- @import AppKit` 再 `po`，内联的 `NSStringFromRect` 不能调，用 `[NSValue valueWithRect:]`。
- 用 Write 整个重写脚本文件后要看一眼可执行位，`script/build.js` 这样丢过一次。
- 提交钩子末尾有一句 `git add -u`，会把所有已跟踪文件的改动都放进暂存区。按卡拆提交时要绕开钩子（`git commit --no-verify`），再手动跑钩子里那几步：`bun fmt --staged --write`、`cargo +nightly fmt --check`、`codegraph sync`。跨卡的文件（如 `issue/todo/README.md` 的计数表）用 `git hash-object -w` 加 `git update-index --cacheinfo` 放一个只含本卡那几行的中间版本进暂存区。
- 后台跑的命令，退出码先存下来再打印摘要：`bun script/build.js > 日志 2>&1; code=$?; …; exit $code`。末尾接一条 `tail` 或 `grep`，失败会被报成退出码 0，0203 有一轮拿旧二进制白测了一次。
- 应用不在前台时 `[NSApp keyWindow]` 是 nil，`makeKeyWindow` 改不了，`[NSApp sendEvent:]` 也不把按键分发给它。要验「菜单项到窗口」这一段，调试器附加之后读菜单项、问窗口 `validateMenuItem:`，再把动作沿窗口的响应链送过去（`tryToPerform:with:`）。表达式里给消息接收者写明类型（`(NSWindow*)`、`(NSMenuItem*)`），`objectAtIndex:`、`itemWithTitle:` 这类返回值不带类型，不写明会报 no known method。
- 批量脚本跑之前先确认每个用例都有收尾，也不要把会留下客户端的脚本接进管道。0203 复测时 `batch3.sh` 只结束了四个用例里的两个，又接在管道上，两个客户端留在后台，命令挂了五分钟。
- 用户在用这台机器的时候不要把 web0 激活到前台。0203 里守候了三次「空闲 30 秒再激活」，两次被用户的操作打断，还开过几秒全屏。需要前台才能验的留给人工，卡片里写清楚。
- 锁屏时窗口服务器把桌面上的窗口按 0.9 报告（1024×800 报成 922×721），并且拒绝截取窗口图像，页面里的视口不受影响。判断会话有没有锁读 `CGSessionCopyCurrentDictionary` 的 `CGSSessionScreenIsLocked`；量窗口尺寸用 `--test` 页面自报的 `innerWidth`、`outerWidth`。
- `toggleFullScreen:` 会顺带激活应用，带 `--fullscreen` 或让页面进全屏的用例等于在用户面前开一个全屏空间。
- 客户端现在还不认 `--remote-debugging-port`：`//content` 里远程调试服务要嵌入方自己启动，归 1501。
- 一次只跑一个客户端。`osascript … quit` 只送到其中一个；启动客户端的脚本不要接管道，客户端继承了管道的写端，管道要等它退出才结束。每个用例都写上收尾。
- 用 `CGEvent.postToPid` 投按键：应用不在前台时被丢弃；成为前台后头几秒的按键没有到达页面（0203 的卡片里记了）；这台机器选中的输入法是搜狗拼音，它自带的键盘布局把 `u i o p` 一排键码对应数字，按美式键码投键要给事件附上字符。
- 这台机器的 `cargo` 是 kache（编译缓存）的垫片。`./sh/clippy.sh` 带的 `--fix` 走 `cargo fix` 的路径，会偶发挂死：充当 rustc 包装器的进程停在 `recvfrom` 上，没有 rustc 在跑，处理器的占用是 0（2026-12-09 遇到一次，同样的命令此前两次都过了）。判断办法是看 `ps` 里 `bin/cargo /Users/z/.rustup` 开头的进程有没有子进程。挂住了就结束它，把 `kache/shims` 从 PATH 里摘掉再跑，仍然跑的是 `./sh/clippy.sh`：
  ```sh
  PATH=$(echo "$PATH" | tr ':' '\n' | grep -v kache/shims | paste -sd: -) ./sh/clippy.sh
  ```
  不要去动 kache 的守护进程，那是用户的。
- 界面层按层拆，不按平台拆（总纲第三节第 11 条）：判定在 `embed/rust/`，接 `//content` 在 `embed/client/`，平台代码一个平台一个目录 `embed/platform/<平台>/`，由 GN 选文件；`embed/client/` 里不写平台的条件编译。右键菜单、JS 对话框、查找不做界面，是用户 2026-12-09 定的（第 3 节）。要加界面之前先问：`//content` 有没有缺省就够用的去处。
- GN 构建里的 Rust 只能用 `engine/src/third_party/rust/` 里已有的 crate（没有 `objc2`、`jni`、`gtk`），所以界面代码现在只能是 C++、ObjC 或 Java。
- Electron 的浅克隆在 `/tmp/electron-src`，只读参考，机器重启后可能就没了。`./search.sh` 索引不了它，只能 grep。
- `BUILDFLAG(X) && …` 写在一个条件里，特性关闭的构建会报 `-Wunreachable-code` 告警，要写成 `#if BUILDFLAG(X)`。默认构建没有告警，不代表关掉特性后也没有：特性关闭的构建要另编一次看。
- 特性关闭的构建：把默认输出目录用 `cp -Rc` 克隆一份到 `engine/out/<build_key>/`（`build_key` 由 `bun script/build.js --features <列表> --dry-run` 给出，列表是默认构建的特性表去掉要关的那几个），再 `bun script/build.js --features <列表>`，增量只编受 buildflag 影响的几个文件。测完删掉克隆目录。
- 测试窗口可能出现在用户正在看的桌面上。`run.sh` 会打印每个窗口的 `on=`：`on=true` 就在用户眼前，这时不要开面板（sheet、对话框），用例越短越好。0204 有一轮对话框验证结果自相矛盾（面板被按了 OK、窗口被关掉，驱动脚本都没做这两步），最可能就是用户点了它。
- 用户发消息会打断正在跑的 Bash，被中断的用例可能留下客户端。动手前先 `ps -axo pid,command | grep web0.app/Contents/MacOS/web0`，有就照 `end.sh` 的办法收掉。
- lldb 表达式的几条：变量名不能和已有符号同名（`one`、`d` 都会报警），用 `entry`、`text` 这类；要读出 NSString，就让最后一条语句是 `(NSString *)[x copy]`；`performSelector:` 的选择子写错会抛 ObjC 异常，表达式被中断，进程照常；步骤的时间记在单独的文件里，别混进 `steps.txt`（`point.py` 读它的第二列）。
- zsh 里 `set -- $var` 不按空格分词。批量用例别用 `"名字 网址"` 的字符串循环，用 `名字|网址` 再切，或者写 bash 数组。
- 不需要界面的对话框：`WebContentsDelegate::ShouldSuppressDialogs` 回真，`//content` 自己回答，客户端不用 `JavaScriptDialogManager`。右键同理：不实现 `GetWebContentsViewDelegate` 就没有菜单。
- 子代理审查要写明只读、不构建、不碰测试目录；它在跑的时候不要改它正在看的文件。
- Rust 的两条：`Rule.allow_li` 借着名单的 `Vec`，不能边 `push` 边存切片（E0502），先读一遍、存下拥有的名单，再建一遍规则；`mojo::StructPtr` 的 `back()` 返回的是指针，要解引用才能绑定到引用。
- `std::string_view` 不能指着 `base::UTF16ToUTF8` 这类返回临时 `std::string` 的结果，clang 报 `-Wdangling-gsl`，是真问题，不是可以略过的告警。
- 只有真面板才走得到的代码（文件对话框对 `accept` 的解析）没法在测试模式里跑到：临时加一行日志、重建、在 `--test` 下点一遍，验完删掉日志再重建。别为此开真的面板，用户在用这台机器。

## 1. 待办清单

按优先级排。

### 1. 已完成（2026-12-08）

- 改名提交 `6b964bc` 已推送至 `origin/main`。
- 改名漏网字样（`issue/index.md` 与 `0203_native_window_load.md`）已清理。
- P03 插件体系（0301–0309）已按「纯 JS ESM 按需导入、不透明 GC 句柄 + `v8::Private` 防环、`ExternalMemoryAccounter`、自动 V8 Fast API、JSDoc 存根、`--watch` 热重建」深度修订完成。
- 新工期 P13（`issue/todo/13_window_tray_host/`，1301–1306）已完成建卡并与 `issue/index.md`、`issue/todo/README.md` 同步。
- 新工期 P14（`issue/todo/14_app_scaffold_cli/`，1401–1407）已完成建卡：基于 `clap_args` 与 `serde_nt`（`web0.nt`）的 5 端 × x86/arm 脚手架 CLI、SVG 裁剪与 5 端图标/产品图生成、`dylib`/`static`/`rebuild` 三模式与 Docker + `cargo-zigbuild` 交叉编译模板，并已同步 `issue/index.md`、`issue/todo/README.md`、`0309` 与 `1203`。

### 2. 已完成（2026-12-08 下一段）

- 0201 已归档：`web0.app` 产出、启停验证、基线体积、三个检查器与 `gn check`。基线在 `issue/baseline_mac.md`，含 147 MB 可执行文件的按符号归因。
- 0401 的三个零风险参数已进 `PURGE_LI`（HSTS 预载表、编译提示、about_credits），实测裸体积 164.4 → 163.6 MB、`zstd -19` 58.5 → 57.8 MB。
- 参考 Electron（161.0.8206.0）与 QtWebEngine 的构建参数对照完成，结论在 `issue/index.md` 第八节第 26–30 条。要点：`gn gen` 读整棵树（5,031 文件、37,511 目标，`--root-target` 不改变），所以被 chrome/ 断言锁住的开关要靠断言处补丁，不靠窄图；SwiftShader 在产物里存活符号为 0，关它只省构建时间。
- 1402 `web0_cfg` 已归档；1403 `web0_icon` 已归档（两轮审查，集成测试 13 个加单元测试 4 个，`file`、`sips`、`iconutil` 验收 `.icns` 与 `.ico`）。

### 3. 已完成（2026-12-08 第三段）

- `opt-size` 档实测并进 `issue/baseline_mac.md`：可执行文件 146.3 → 127.2 MB（−13%），裸体积 163.6 → 144.6 MB，`zstd -19` 55.1 → 49.6 MB。
- 重规划，用户的原话在第 3 节。落地的地方：
  - 目录按「给谁用」分层，0107 已归档：`crate/sdk/`、`crate/tool/`，`builtin/` 与 `dev/` 等它们的卡来了再建；`app/` 放应用；补丁规则进 `patch/rule/`。规则在 `issue/index.md` 第三节。
  - 新工期 P15（1501–1506）：DevTools 远程调试与 `devtools` 特性、离屏渲染 `offscreen`、`web0_cdp`、视觉脚本、参考应用、十个目标的出图矩阵。DevTools 的剪裁定了：前端的 `devtools_resources.pak` 4.45 MB 随特性开关，默认关；后端的代码约 1.7 MB 留着。
  - Tauri 的调研结论并入 0309、1405、1406、1407：`tauri-bundler`、`tauri-utils`、`cargo-mobile2`、`tauri-macos-sign` 只作参考，它们都绑着 Tauri 的配置与 `serde_json`；`tauri-winres` 可以直接用。
  - 跟进 Chromium 的补丁流程并入 1201：升级后 `--check` 报漂移候选、`--upstream-diff <旧 tag>`、参数有效性检查。提交的规矩在 `issue/index.md` 第七节第 9 条：一卡一提交，纯搬家自成一个提交。
- 脚本清理：`featureMatrixCheck` 在生成文件过期时崩溃而不是报告，已修；`script/build.js` 与 `script/gnGen.js` 共用一张选项表 `GN_SPEC`；失败打印收成 `lib/arg.js` 的 `errExit`。看过没有改的：`lib/host.js` 与 `script/lib/gnArg.js` 的平台表键不同，不算重复；`web0_cfg` 与 `web0_icon` 各自校验裁剪参数是有意的，清单入口从严，库入口对算出来的框放宽一个舍入；`package.json` 里的 `yargs` 来自 `sh/init/package.json` 模板，`@3-/cargo_upgrade` 被 `sh/dist.sh` 用 `bun x` 调。
- 1505 参考应用 `app/sysinfo`，已认领，留在进行中：`sampler.rs` 读主机，速率、内存、进程表的排序与过滤是不依赖主机的纯函数；页面七个文件，没有 `web0:sysinfo` 时用 `ui/mock.js`，接口约定写在它的开头；六个桌面目标 `cargo check` 通过。等 0303、0305、0306 落地后写 `bind.rs`，Android 与 iOS 等 1506。
- 0202 单进程启动与退出：客户端作为完整的嵌入方跑了起来，页面在进程内渲染器里渲染，启停的退出码都是 0，双窗口共享一个 host。0203 之前没有菜单栏，⌘Q 与 ⌘W 不生效。

### 4. 已完成（2026-12-09）

- 0202 过了两轮审查，归档到 `issue/done/02_embed_core_mac/`。审查的修改：`Profile` 按 content_shell 的两阶段关停；退出句柄先判空再跑；客户端包含的头文件在 GN 里依赖得到，`gn check //web0:web0_client` 零错误；`content/public/common/content_switches.h` 的可见性上游写死成 `//content/*`，按锚点加了一条补丁 `patch/rule/contentGn.js`，补丁现在 15 条；`embed/client/main.cc` 的编译告警没有了。
- 0202 的测试记录在卡片里。最终构建上六次启停退出码都是 0；User-Agent 与品牌列表经探针页核实；空闲测了二十分钟、十分钟（`sample` 采样归因，85 万多个线程采样点里不在等待类系统调用上的不到 15 个）和意外的一百零七分钟，内存与线程数都不涨，处理器时间折合不到一个核的 0.1%。
- 窗口被缩成 922×721 的一次意外，0203 查到了原因：那几次运行都在锁屏期间，系统把桌面上的窗口按 0.9 报告，页面里的视口不变。客户端不用改，记在 0203 卡片第二节第 13 条。
- 第二轮审查之后的小改动（三处直接包含、关停顺序、补丁测试夹具）照审查给的写法落地，用 `gn check`、构建和测试验证过，没有再开第三轮审查。
- 用户问过窗口层为什么不用 winit。结论在第 2 节末尾，现在按它定下，见第 3 节。

### 5. 已完成（2026-12-09 第二段）

- 用户要一份「默认注入窗口函数、启动脚本建初始窗口、安全、性能、单进程多线程」的详细规划。落成了新工期 P16（`issue/todo/16_main_script_capability/`，1601–1605）五张卡，P13 的 1301、1302、1303、1306 按它修订，0203、0205、0302、0306、1407 各改了受影响的条目；`issue/index.md` 新增第十节（应用模型）与第八节第 32 条。设计要点在第 2 节「主脚本、默认注入与能力模型」里。`bun tool/issuePlanCheck.js` 与 `bun tool/issueRefCheck.js` 都是 0 错误。
- 1503 `web0_cdp` 做完并归档（`crate/dev/cdp/`）：集成测试 14 条加文档测试 1 条，nextest 14 条；README、使用演示 `examples/eval.rs` 对着无头的 Chrome 跑通。nextest 下管道那一条失败的原因是 `dup2` 在两个号相同时什么也不做，close-on-exec 的标志留在描述符上，Chrome 一 exec 就把它关了（细节在卡片第二节第 10 条）。子代理按规范审查后改了 8 处，其中一处是真问题：管道模式下消息已经在 `BufReader` 的缓冲里时，`event_wait` 先 poll 裸描述符，看不到它，会白等到超时。`./sh/clippy.sh` 顺手改的两个文件（`app/sysinfo/src/sampler.rs`、`crate/tool/icon/src/svg.rs`）是按 `-W clippy::absolute_paths` 把完整路径换成了导入，保留。
- P16 的规划开子代理做过一轮只读审查，27 条发现全部落地，复跑两个校验仍是 0 错误。改动较大的几处：`--test` 改成接受页面或清单（给清单时主脚本照跑，否则 P13、P16 一半的端到端用例没有载体）；全局 `web0` 保持访问器、由宿主记住绑定的结果（冻结之后不能把访问器改写成数据属性）；插件库改在启动时的 UI 线程上加载，0302 相应改写；主脚本的停止先 `TerminateExecution`，超时就直接结束进程，不带着活着的 isolate 去拆进程；窗口白名单与导入白名单统一用 `origin_li`；窗口类别与导航去向改成数值常量；`win:write` 补上显隐与聚焦，一次调用跨两个能力时缺一个就整次拒绝。

### 6. 已完成（2026-12-09 第三段）

- 0203 做完并归档（`issue/done/02_embed_core_mac/0203_native_window_load.md`）：`client.json` 与 `--config`、`--window-size`、`--fullscreen`、`--frameless`、`--test`；`NativeWindow` 平台接口与 macOS 的 `NSWindow`；代码建的菜单栏（⌘Q、⌘W 生效）；`Window` 作为 `WebContentsDelegate` 与 `WebContentsObserver`（`window.open` 的新窗口、全屏、鼠标锁、标题、错误页）；User-Agent 的品牌取自配置的 `name`。测试记录在卡片第三节，留下的待办在下面。
- 子代理审查抓到一个会崩的缺陷：`AddNewContents` 里无条件写 `*was_blocked`，而页面保留 opener 时 //content 传的是空指针，普通的 `window.open` 会崩。已修并复测。其余落地：页面要的窗口尺寸按上下限钳制；带值的开关支持 `--name <值>` 的写法，取值读 `main()` 存下的原始 `argv`（这个树的 `base::CommandLine` 把开关与参数分开存，读不出相邻关系）；复数标识符改掉；`LevelOf` 的 switch 写全；C++ 过了一遍树里的 clang-format。审查建议的 BOM 处理实测不需要，这个树的解析器接受带 BOM 的文件。
- 这个树的 API 与常见写法不同、编译时才知道的九处，记在卡片的代码里：`base::DictValue`、`base::ListValue`（不是 `base::Value::Dict`）、`base::JSON_PARSE_CHROMIUM_EXTENSIONS` 在命名空间一层、`base/strings/escape.h`（`net/base/escape.h` 没有了）、`switches::kDisableBackgroundingOccludedWindowsForTesting` 在 `ui/base/ui_base_switches.h`、`PreCreateMainMessageLoop()` 返回 `void`、`RendererResponsive` 带两个参数、`ui::PAGE_TRANSITION_AUTO_TOPLEVEL`、`WebContents::GetWeakPtr()`。
- 加载失败要在 `DidFinishNavigation` 里看 `GetNetErrorCode()`，`DidFailLoad` 是渲染进程一侧的信号，浏览器进程发起的导航失败时不到那里。四类失败都验过。Python `http.server` 的 404 页标题是 `Error response`，那是一个正常的 HTTP 响应，不是加载失败。
- README 的「运行客户端」一节按 0203 的行为重写：配置文件、命令行开关、测试模式与锁屏的注意事项。
- 0203 第二轮审查的修改：带值的开关按 UTF-8 读（`GetSwitchValueASCII` 对带中文的路径返回空）；配置文件的错误累积后一行报完；Windows 上 `argv` 改读 `GetCommandLineW()`，这条分支还没有编过，随 0901 的 Windows 构建验证。
- 页面只写一边尺寸的弹窗，修了两遍才对。第一遍只改了取值的写法，判断还留着 `ask.IsEmpty()`，而 `gfx::Size::IsEmpty()` 任一边为 0 就是真的，//content 对页面没写的那一边给的正是 0。中间错怪过 AppKit，以为它把窗口放大到内容视图的尺寸，照这个错判加了 `setContentSize:`，后来用一个不上屏的小程序证明是视图被改成窗口的尺寸，已撤。定位靠的是让主窗口换一个尺寸再开窗：弹窗跟着主窗口变，说明取到的是配置的尺寸。第三轮审查把判断换成 mojom 自带的 `has_width` 与 `has_height`，页面写 `width=0` 也算写了。
- 回归时发现并修掉两处。无边框窗口按 ⌘W 关不掉：菜单项连的是 `performClose:`，它要窗口带关闭按钮，AppKit 对无边框的窗口不认可这个动作，硬调用只响一声。现在连 `Web0Window` 自己的 `closeFromMenu:`，声明在新文件 `embed/platform/mac/window_mac.h`。页面开出的窗口不再继承配置的无边框，一律带标题栏。两种形态都只在后台核对过从菜单项到窗口这一段。
- 第三轮子代理审查只看这一段增量，三条建议都落地了（上面的 `has_width`，菜单文件导入 Objective-C 头用 `#import`，`windowShouldClose:` 传窗口自己）。之后重建，弹窗、⌘W、配置、错误页、九种开关写法、UA、帧率在最终构建上复测过。

### 7. 已完成（2026-12-09 第四段）

- 0206 做完并归档（`issue/done/02_embed_core_mac/0206_policy_rust.md`）：`embed/rust/policy`，树内 Rust crate `web0_policy`，来源通配符与规则表，C 接口在 `embed/include/web0_policy.h`；权限委托与 `getUserMedia` 的两个入口都问它。集成测试 20 个加文档测试 1 个。
- 0204 做完并归档（`issue/done/02_embed_core_mac/0204_embedder_ui.md`），范围比认领时窄：用户要求极简，右键菜单、JS 对话框面板、查找面板全部删掉（第 3 节）。留下的都是平台无关的代码：权限、剪贴板、拖放、文件选择（`ui::SelectFileDialog`）、缩放的菜单项。`embed/platform/` 下只剩 `native_window.h`。
- 两轮子代理审查的修改都落地了。真问题四个：被取消的对话框永不释放（随面板一起删掉了）；只写日志的文件对话框延迟取消时绑的是裸的 listener，改成绑对话框；新请求到来时旧的文件面板不收，改成放开对话框的引用；协议写 `*` 时写了的端口永远匹配不上 https 的省略端口，改成按请求的协议比较。
- 第三轮子代理审查（只读，看 0204 与 0206 的最终树）的修改也落地了：`TakePolicy` 停在第一条写错的规则上（漏掉一条，引擎会把它后面的数错）；不是设备的流（标签页、桌面、屏幕捕获）明确拒绝并打一行日志，策略放行 `display-capture` 时页面得到 `NotAllowedError`，有端到端用例；`accept` 里的 MIME 类型改问引擎的 `net::GetExtensionsForMimeType`，手写的扩展名表删了，扩展名编成一组；`permission.cc` 的类型只算一次；`window.cc` 去掉两个用不上的头文件与 `//ui/events:events_base`；`IsModuleAllowed` 带上 fenced 标记；几处注释按引擎的调用点重写。
- 特性关闭的构建验过：`clipboard`、`drag-drop`、`file-dialog` 关着时文件选择回「没有选中」，剪贴板走内存（先粘贴得到空，页面复制一段再粘贴读回同一段，系统剪贴板的格式清单前后一致）。克隆的输出目录验完已删。
- 总纲加了三条：第三节第 11 条（平台差异只住在两处，按层拆），第八节第 34 到 36 条（对话框、右键、文件选择不需要嵌入方的平台代码；界面代码写不成树内 Rust），第十节第 9 小节两条没选的做法。Electron 的做法记在第八节第 35 条。

### 8. 已完成（2026-12-09 第五段）

- 0205 的引擎写在树内 Rust crate `web0_site`（`embed/rust/site`）：网址路径分段百分号解码、拒绝 `..` 与分隔符与各平台不收的字符、canonicalize 之后必须在应用目录之内（符号链接指出去也拦）、目录给 `index.html` 或要求补斜杠、按扩展名定类型。C 接口在 `embed/include/web0_site.h`，集成测试 14 个加文档测试 1 个。
- C++ 一侧是薄壳：`ContentClient::AddAdditionalSchemes` 登记 standard、secure、service worker 三个表；新的 `RendererClient` 在 `RenderThreadStarted` 里给 Blink 补上 fetch、service worker、referrer 三张表（`//content` 调完马上锁）；`BrowserClient` 的四个钩子分别给导航、worker 主脚本、Service Worker 更新、子资源发加载器，后三个只在发起方是 `app://localhost` 时给。加载器照 `file_url_loader_factory.cc` 的做法：自删除的 factory、自持有的 loader、读盘进阻塞线程池、数据管道发送、301 自己拼 RedirectInfo。
- `//content/common` 的 `visibility = ["//content/*"]`，`webui::SendData` 与 `GetRequestedRange` 用不上，发送那五十行自己写了（`BytesSource` 加 `DataPipeProducer`）。原来打算依赖内部目标，卡也相应改写。
- 端到端全过：`app://localhost/` 上的 module、`fetch`、中文 `.txt`、`contentType`、`isSecureContext`；`Range: bytes=2-5` 得 206 与 `bytes 2-5/10`；多段与越界得到 `TypeError`；Worker 取脚本并 fetch；Service Worker 登记、重载后受控、`respondWith` 生效；`start: "sub"` 落在 `app://localhost/sub/`；编码的斜杠、反斜杠、`%00`、非 UTF-8、符号链接全是 403 并各有一行日志；`http://127.0.0.1` 的页面 fetch、`<img>`、`<script>` 取站内文件全部失败；没有 `app` 时 `app://` 打一行日志、客户端照常退出；`app` 指错目录或指到文件退出码 2。
- `./test.sh` 72 个 bun 测试、90 个 cargo 测试全过；`./sh/clippy.sh` 通过；`gn check` 通过。

### 9. 待办

- （已做）`b21b8e9` 之后的改动已按卡提交在分支 `dev` 上，见第 0 节。当时的两条命令是：
  ```sh
  git add -A Cargo.toml Cargo.lock crate/dev/cdp app/sysinfo/src/sampler.rs crate/tool/icon/src/svg.rs && git commit -m "feat: web0_cdp，DevTools 协议客户端 (1503)" -- Cargo.toml Cargo.lock crate/dev/cdp app/sysinfo/src/sampler.rs crate/tool/icon/src/svg.rs
  git add -A embed patch README.md i18n issue todo.md && git commit -m "fix: 0202 审查后的补齐与归档 (0202)；规划 P16 主脚本、默认注入与能力模型" -- embed patch README.md i18n issue todo.md
  git status --short
  ```
  这两条后来没有照用：三摊改到了同一批文件，`git add -p` 在这个环境里用不了，改成上面说的三个提交。
- 1503 留下的两个已知取舍，记录在卡片里：读写都是阻塞的，没有读超时（页面里的求值不返回就一直等，只有 `event_wait` 带时限）；管道只支持 ASCIIZ 模式，不支持 `--remote-debugging-pipe=cbor`。
- P16 的四件设计取舍已按建议定下，见第 3 节。内容在第 2 节「主脚本、默认注入与能力模型」的末尾：主脚本放独立线程且接口全异步；默认注入只读的全局 `web0`（推翻了 0302 原来不挂全局的约束）；最后一个窗口关闭后默认退出，托盘或 `keepAlive` 保活；窗口层不用 winit，macOS 用 `NSWindow`，Linux 与 Windows 用 `views::Widget`。
- 下一张卡按编号是 0207（配置读取迁到 Rust，要 0205、0206），之后是 1601（主脚本运行时）；0302 → 0306。链路是 1301 → 1302（要 0302）→ 1602 → 1603（要 0306、1601）→ 1303 → 1604 → 1605（要 1304）。
- 0205 留下的、等有需求再做的记在卡片第二节第 11 条：V8 代码缓存、`frame-ancestors`、大文件、Android 与 iOS 的资源不在普通目录里。
- 0203 留给人工的验收，都要客户端在前台或动到用户的输入法与剪贴板：⌘W 关掉页面开出的窗口、无边框窗口上真实按下的 ⌘W（菜单项的动作换过，只在后台核对过）、Tab 切换焦点、滚动、Esc 退出全屏、中文输入法的候选与上屏、真实的 Cmd+C/V、切换外接显示器的分辨率。
- 0203 留下两个没有查明的现象，记在卡片第三节：应用成为前台后头几秒的按键没有到达页面，日志里有输入法服务的 mach port 报错，不确定真实用户是否受影响，等人工试过再决定要不要开卡；一个 500×500 的无名窗口只在按键进了输入框之后出现，来源没查。
- 关闭按钮本身的点击仍没有自动化（界面脚本没有辅助功能权限）。0203 验证了与它同一个原生路径的 ⌘W，关闭按钮留给人工。
- 1505 的 `bind.rs` 等插件 SDK；在那之前客户端里打开的页面用的也是假数据源。
- 五端打包卡之前，被断言锁住的五个参数（`enable_pdf`、`enable_printing`、`enable_extensions`、`safe_browsing_mode`、`enable_swiftshader`）要另立一张补丁卡。
- 旧构建目录 `engine/out/161.0.8207.0-aarch64-apple-darwin-static-4403b9e301a3`（4.9 GB）与 `…-795756fbd946`（1.8 GB）作废，删之前跟用户确认。`…-ab9042bf29da`（12-08 22:09 的构建）现在也不用了，当前的是 `…-9b9d4e316b28`，要不要留同样问用户。
- `crate/sdk/plugin_derive` 对 `web0_plugin` 的未使用依赖等 0303 用到后自然消失。

## 2. 新规划的调研笔记

用户的原话：「怎么比较方便的用 js 创建窗口（多线程模式的窗口渲染），怎么设置窗口的模式（需要区分哪些平台有多窗口），怎么设置系统托盘（可以作为演示的动态库，不需要内置），怎么做无边框窗口的拖拽（类似电子宠物）……rust 开发 api 设计（参考 napi rs）」。

状态：这些后来落成了 P13（`issue/todo/13_window_tray_host/`）的六张卡，卡里没有定下来的仍标在「待核实」里。

### 已经核实的源码事实

行号对应 `engine/src` 的 `161.0.8207.0`。

- `window.open` 和 `target=_blank` 走 `WebContentsDelegate::AddNewContents`，新的 `WebContents` 连同 `blink::mojom::WindowFeatures` 一起交给嵌入方，位置和尺寸在里面：`content/public/browser/web_contents_delegate.h:205`。同一个文件里还有 `IsWebContentsCreationOverridden`（`:410`）、`CreateCustomWebContents`（`:427`）、`WebContentsCreated`（`:441`）、`CloseContents`（`:240`）、`SetContentsBounds`（`:244`）、`ActivateContents`（`:215`）、`GetIsAlwaysOnTopPopup`（`:546`）、`GetWindowShowState`（`:563`）、`GetWindowBoundsInScreen`（`:827`）。
- Additional Windowing Controls：`CanUseWindowingControls`（`:551`）、`MinimizeFromWebAPI`、`MaximizeFromWebAPI`、`RestoreFromWebAPI`、`SetResizableFromWebAPI`（`:555` 起），Android 与 iOS 上没有这一组。
- 无边框拖拽有现成机制：页面写 CSS 的 `-webkit-app-region`，Blink 算出可拖拽区域，嵌入方在 `WebContentsDelegate::DraggableRegionsChanged` 收到，转交给原生窗口：`web_contents_delegate.h:903`。
- 窗口的形态开关在 `views::Widget::InitParams`：`TYPE_WINDOW` 是带装饰的窗口，`TYPE_WINDOW_FRAMELESS` 是无装饰的窗口（`ui/views/widget/widget.h:240`）；透明度 `WindowOpacity::kTranslucent`（`:254`），注释写明可缩放的窗口在 Windows 上不能透明（`:365`）；`accept_events`（`:373`）；`z_order` 不取 `kNormal` 就是置顶（`:382`）。`force_show_in_taskbar` 字段已经被删（`:234` 的注释），不进任务栏要另找办法。
- 0202 第 4 条与 0203 第 8 条已经定了多窗口的底子：每个窗口一个 `WebContents`，全部窗口共享同一个 `BrowserContext`，所以至多一个 host。`RenderProcessHost::GetCount()` 在 161 已经没有了，用 `AllHostsIterator()` 数；0202 实测最后一页销毁后 host 自己清掉。

由上一条推出来、要用测试确认的结论：所有窗口的页面跑在同一条 `Chrome_InProcRendererThread` 上，一个窗口里的死循环会卡住其它窗口的脚本和布局。确认之后写进 `issue/index.md` 第八节。

### 这些路径不存在，不要引用

上一个会话按印象找过，都不存在：`content/public/browser/web_contents_view.h`、`ui/views/win/desktop_window_tree_host_win.h`、`ui/platform_window/win/desktop_window_tree_host_win.h`、`ui/platform_window/x11/desktop_window_tree_host_x11.h`。Windows 与 X11 的桌面窗口宿主在别处，用 `./search.sh` 或 grep 找 `UpdateDraggableRegions`。

### 待核实

- macOS 上内容视图是否认可拖拽区域。`content/app_shim_remote_cocoa/web_contents_view_cocoa.mm` 一共 675 行，330 行之后没有 `mouseDownCanMoveWindow`，前 330 行和 `content/browser/web_contents/web_contents_view_mac.mm` 没看。
- Windows 与 X11 的 `DesktopWindowTreeHost` 怎么消费 `DraggableRegionsChanged` 给的区域。
- 透明页面怎么开：`WebContents` 或 `RenderWidgetHostView` 的背景色带 alpha 之后 Blink 是否就透明；X11 要有合成器。
- 鼠标穿透：macOS 的 `ignoresMouseEvents`、Windows 的 `WS_EX_TRANSPARENT`、X11 的输入区域；Wayland、Android、iOS 大概率没有。
- 不进任务栏或 Dock：Windows 的 `WS_EX_TOOLWINDOW`、X11 的 `_NET_WM_STATE_SKIP_TASKBAR`、macOS 的 activation policy。macOS 那一个是应用级的，不是窗口级的。
- 合成线程的模型：单进程下每个窗口有没有自己的合成线程。
- Blink 侧 `-webkit-app-region` 在哪里变成 `blink::mojom::DraggableRegion`。

### 平台能力表草稿

下面是平台知识，没有在本项目里核实，逐格核实之后才能写进卡片。

| 能力 | macOS | Windows | Linux X11 | Linux Wayland | Android | iOS |
|---|---|---|---|---|---|---|
| 多窗口 | 有 | 有 | 有 | 有，位置不可控 | 一个 Activity 一个窗口 | 多个 `UIWindow`，iPad 多 scene |
| 无边框 | 有 | 有 | 有 | 有 | 有 | 有 |
| 透明背景 | 有 | 可缩放的窗口没有 | 要有合成器 | 待核实 | 有 | 有 |
| 置顶 | 有 | 有 | 有 | 一般没有 | 没有 | 没有 |
| 不进任务栏或 Dock | 有 | 有 | 有 | 待核实 | 不适用 | 不适用 |
| 鼠标穿透 | 有 | 有 | 有 | 没有 | 没有 | 没有 |
| 系统托盘 | 有 | 有 | 有 | 有 | 没有 | 没有 |

托盘在 `//content` 与 `//ui` 里没有实现，Chrome 自己的在 `//chrome/browser/status_icons`，不在本客户端的链接范围里。所以托盘做成插件，直接调平台接口：macOS 的 `NSStatusItem`，Windows 的 `Shell_NotifyIconW` 加一个隐藏的 `HWND`，Linux 的 StatusNotifierItem，走 D-Bus。

### 设计方向

- 客户端内核保留一个窗口管理器：创建、关闭、改样式、改位置都在 UI 线程，`DraggableRegionsChanged` 在这里转交给原生窗口，平台能力表也在这里。
- 窗口管理器通过 C ABI 暴露给插件，是宿主函数表里新增的一组，0301 第 3 条留了这个口子。除了窗口操作，还要有「把闭包投到 UI 线程执行」，托盘在 macOS 上必须回主线程。全部是异步的，JS 线程发起，UI 线程执行，结果经 0306 的唤醒回到 JS 线程。
- JS 接口 `web0.window.*` 由一个随客户端发布的 Rust 插件提供，和第三方插件用同一套 SDK，`window` 是保留名。托盘是可选的演示插件，不内置。电子宠物是端到端的演示：无边框、透明、置顶、不进任务栏、可拖拽、可选穿透。
- 拖拽有两条路，都提供：页面上写 `-webkit-app-region: drag`，按钮上写 `no-drag`；以及程序化的开始拖拽，给自定义行为用。

JS 侧大致长这样：

```js
const pet = await web0.window.create({
  url: 'pet.html', width: 320, height: 320, mode: 'pet',
})
pet.on('move', ({ x, y }) => {})
await pet.setBounds({ x: 100, y: 100 })
await pet.close()
web0.window.capabilities()
```

窗口模式预设：`normal`、`frameless`、`transparent`、`pet`、`tool`、`fullscreen`，每个预设是一组开关的缩写。`capabilities()` 返回当前平台支持哪些，不支持的调用直接拒绝并说明原因，不在各平台悄悄降级。

Rust 侧沿用 0303 的 `#[function]`，宿主服务是带类型的异步方法：

```rust
#[function]
async fn create(env: Env<'_>, opts: WindowOpts) -> Result<WindowId> {
    env.host().window_create(opts.into()).await
}
```

- 工期拆分建议，六张卡：窗口管理器（C++）；宿主函数表里加服务一组，加 Rust 的 `host` 模块；窗口插件；各平台的无边框、透明与可拖拽区域；托盘演示插件；电子宠物演示。前置依赖是 0302、0306、0308，非 macOS 的部分依赖各平台的窗口卡。
- 容易踩的坑：UI 线程与 JS 线程之间的每一次往返都是异步的，窗口事件要并发投回页面所属的线程；上下文销毁后迟到的窗口事件要丢掉；所有窗口共用一条渲染线程，重活放 Rust 侧的 `spawn_blocking` 或 worker，不要同步调用。

### 窗口层为什么不用 winit

2026-12-09 用户问「你为什么不用 winit」。下面是对着源码核过的回答，现在按它定：窗口层不用 winit。

- 主循环只能有一个主人。`ContentMain()` 在主线程跑 `MessagePumpNSApplication`（`./engine/src/base/message_loop/message_pump_apple.mm:795`）：它要求 `NSApp` 是实现了 `CrAppProtocol` 的类，没在跑就自己 `[NSApp run]`；发现已经在跑，就自己用 `nextEventMatchingMask` 加 `sendEvent` 循环把事件取走。winit 的 `EventLoop::run_app` 的文档原话是 "Run the application with the event loop on the calling thread"，它也要当这个主人。
- 输入经 winit 是有损的。内容视图靠 AppKit 直接调它的方法：`performKeyEquivalent:`、`interpretKeyEvents:`、输入法的 `NSTextInputClient`、`validateUserInterfaceItem:`，都在 `./engine/src/content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm`。winit 把 `NSEvent` 翻译成自己的 `WindowEvent` 再交给 Rust，输入法的组合过程、按键等价物、菜单校验翻译不过去。
- 要的窗口能力内核已经带：macOS 是 `NSWindow` 的 style mask、`setOpaque:`、`setLevel:` 与 `setIgnoresMouseEvents:`（content_shell 自己就这么做），Linux 与 Windows 是 `views::Widget::InitParams` 的无边框、半透明、置顶，外加 `-webkit-app-region` 到 `DraggableRegionsChanged` 的拖拽，1301 把它们收进窗口管理器。
- winit 仍然用得上的地方是不承载网页的原生窗口，比如纯 Rust 画的托盘弹窗；托盘按用户的决定是演示插件、不内置。
- 窗口逻辑要用 Rust 写的需求，现有设计已经给了：窗口管理器在内核的 UI 线程，Rust 经宿主函数表拿到带类型的异步 API（1301、1303）。

### 主脚本、默认注入与能力模型

2026-12-09 用户的原话：「应该把创建窗口，创建什么类型的窗口，是不是要实现透明背景拖拽等等，默认注入函数到js，方便函数实现这些 \n 怎么设计，怎么保证安全性，怎么保证性能，架构是什么，你思考规划一下 \n 比如启动的时候，应该导入一个脚本，进行初始窗口的创建，怎么单进程多线程，怎么设计，很多问题，你都自己规划细化一下」。

规划落在 P16（1601–1605）与 `issue/index.md` 第十节。上面「设计方向」里那段 `web0.window.create` 的示意已经被 1303 的新接口取代，以卡片为准。下面是这次对着源码核出来的事实，和四件设计取舍。

核实过的事实（行号对应 `engine/src` 的 `161.0.8207.0`）：

- 启动时进程里没有 V8。`gin::V8Initializer::Initialize` 是进程级的一次性守卫（`gin/v8_initializer.cc:563`），单进程下由渲染线程上的 Blink 调；渲染线程到第一个 `RenderProcessHostImpl` 启动才创建（`content/browser/renderer_host/render_process_host_impl.cc:2113`）。所以主脚本的 isolate 必须排在渲染器预热之后，客户端也不能抢先初始化 V8，否则 Blink 随后设的标志被整段跳过。
- 预热的入口：`SiteInstanceImpl::GetOrCreateProcess`（`content/browser/site_instance_impl.cc:405`）建出进程内 host，但新 host 不自动启动，要显式调 `Init()`；Service Worker 的进程管理器就是这么做的（`content/browser/service_worker/service_worker_process_manager.cc:177`）。就绪信号是 `RenderProcessHostObserver::RenderProcessReady`（`content/public/browser/render_process_host_observer.h:27`）。回收时机（没有站点的进程内 host 什么时候被回收）没有核实，所以卡里写的是预热用的 `SiteInstance` 持有到应用结束。
- 不经 Blink 的 isolate 有先例：`gin::IsolateHolder::IsolateType::kUtility`，注释写明是 PDFium 与 ProxyResolver 的（`gin/public/isolate_holder.h:68`）。
- 树里没有现成的裸 isolate 模块运行器：`gin/modules/` 只有 `console`（`gin/modules/console.h:17`），`gin/shell_runner.h` 只跑经典脚本。ES 模块要对着 `v8::Module` 自己写：`v8/include/v8-script.h:187`，解析回调 `:238`，`InstantiateModule` `:259`，`Evaluate` 返回 Promise `:283`，合成模块 `:371` 与 `:401`。动态导入的回调在 `v8/include/v8-isolate.h:811`，`import.meta` 在 `:830`。上下文自带微任务队列是 `v8::Context::New` 的参数（`v8/include/v8-context.h:122`）。
- 导航与建窗的接管点：`NavigationThrottle`（`content/public/browser/content_browser_client.h:1621`，取消在 `content/public/browser/navigation_throttle.h:56`）、`IsWebContentsCreationOverridden`（`web_contents_delegate.h:410`）、`CanCreateWindow`（`content_browser_client.h:1298`）、`OpenURL`（`:1609`）、`HandleExternalProtocol`（`:2494`）。
- `WebContents` 没有公开的后台节流开关（在 `web_contents.h` 与 `web_contents_delegate.h` 里没找到），这是不把主脚本放进隐藏页面的原因之一。
- `Atomics.wait` 是否可用是 `gin::IsolateHolder` 的独立构造参数（`gin/public/isolate_holder.h:52`），两参和三参的构造传的是允许，要禁得显式传 `kDisallowAtomicsWait`。`v8::Isolate::TerminateExecution` 的注释写明任何线程都能调（`v8/include/v8-isolate.h:1297-1304`），主脚本的停止靠它。
- 冻结对象上的访问器属性不能改写成数据属性（不可配置），所以默认注入的全局 `web0` 只能一直是访问器。
- CSS 的 `-webkit-app-region` 只管移动，不管缩放；无边框窗口的边缘缩放各平台怎么做还没有核实，记在 1304。
- macOS 上不能照抄「`views::Widget` 承载页面」：content_shell 的 mac 平台委托用的是裸 `NSWindow` 加页面的原生视图（`content/shell/browser/shell_platform_delegate_mac.mm:132`、`:222`），Views 只在 Linux 与 Windows 的委托里。这个构建在 mac 上没有 Aura，`gfx::NativeView` 是 NSView 的包装（`ui/gfx/native_ui_types.h:137`），`WebContentsViewMac` 不是 `views::View`（`content/browser/web_contents/web_contents_view_mac.h:52`）。`//ui/views` 不在客户端的链接闭包里（`//web0:web0` 的 12026 个依赖目标里没有，2026-12-09 用 `gn desc <out> //web0:web0 deps --all` 核实）。所以 macOS 的窗口宿主定为 `NSWindow`，0203 不换，记在总纲第八节第 33 条。
- 清单 `web0.nt` 是 `deny_unknown_fields`（`crate/tool/cfg/src/manifest.rs`），新字段要连 `web0_cfg` 一起加，已写进 1604。

四件设计取舍。2026-12-09 用户把待定的事交给我定（原话见第 3 节），都按下面的建议定下，卡片就是照这个写的，要改就改对应的卡：

1. 主脚本跑在独立的线程与 isolate 上，接口全异步（`open` 返回 Promise）。另一种做法是像 Electron 的主进程那样跑在 UI 线程上，接口可以同步，但应用逻辑会推迟所有窗口的下一帧。1601、1303。
2. 默认注入只读的全局 `web0`，`web0.window`、`web0.app` 与 `plugin_li` 的插件都在上面，ESM 导入照常可用。这推翻了 0302 原来不挂全局的约束（那条是我早先定的，不是用户定的）；用户 12-08 的示意本来也是 `web0.window.*` 的写法。0302 的约束与测试已相应改写，1603。
3. 最后一个窗口关闭后默认退出，托盘里有图标或主脚本调过 `keepAlive(true)` 才常驻。这把 0202 的「最后一个窗口关闭就退出」从硬规则变成了默认值。1604。
4. 窗口层继续用 `views::Widget`，不用 winit（见上一小节）。1301。

## 3. 用户已经定下的

- 项目名 `web0`。上一轮给了 `blink_client`、`blink`、`blinkcore` 三个候选，用户自己另起了这个名字，已经离开 blink 家族。
- 仓内的标识全部跟着改，包括可执行目标、GN 参数、crate 名、C 前缀和 JS 根命名空间，对照表在提交 `6b964bc` 的说明里。
- 托盘做成演示插件，不内置。
- 2026-12-08 的原话：「我们可以创建一个演示应用的crate（你重新整体规划一下目录结构，可以用多层目录，让不同类型内容拆分更加清楚），在各大平台，（3大桌面平台要有arm和x86-64）下用https://crates.io/crates/sysinfo这个跨平台库，做一个跨平台的看系统信息的应用作为demo \n chrome调试、也可以作为可选特性启用，你思考如何剪裁，如何设计优化提交，如何更好的用脚本打patch，这样将来可以跟进chrome的更新而不需要修改太多代码，整体规划，优化，拆分重复代码复用，清理不用的死代码 \n 同时优化交叉编译、离屏渲染的流程（可以拆分crate或者作为特性启用），方便ai自动化开发、用视觉观察、测试 \n 跨平台，我们可以参考tarui的实现，用一些库」。
- 由此定下的：参考应用是一个 crate，`app/sysinfo`，用 `sysinfo` 做跨平台的系统信息面板，目标是三个桌面平台各有 arm64 与 x86-64，再加 Android 与 iOS；Chrome 调试做成可选特性 `devtools`；跟进 Chromium 的更新靠脚本打补丁，少改代码；交叉编译与离屏渲染做成便于 AI 自动化开发、视觉观察与测试的流程，可以拆 crate 也可以做成特性；跨平台参考 Tauri 的实现，用得上的库直接用。
- 2026-12-09 的原话：「应该把创建窗口，创建什么类型的窗口，是不是要实现透明背景拖拽等等，默认注入函数到js，方便函数实现这些 怎么设计，怎么保证安全性，怎么保证性能，架构是什么，你思考规划一下 比如启动的时候，应该导入一个脚本，进行初始窗口的创建，怎么单进程多线程，怎么设计，很多问题，你都自己规划细化一下」。
- 由此定下的：创建窗口、窗口类型、透明与拖拽这些函数要默认注入到 JS；启动时先导入一个脚本，由它创建初始窗口；安全、性能、架构与单进程多线程的模型要有明确的设计。落成 P16，细节在第 2 节「主脚本、默认注入与能力模型」。
- 2026-12-09 的原话：「你决定，继续」。针对的是我列出的三件待定的事：提交怎么切、P16 的四件设计取舍、留给人工的验收怎么办。
- 由此定下的。这三条是我的决定，用户授权我定，不是用户逐条看过的：P16 的四件按第 2 节的建议（主脚本独立线程与 isolate、接口全异步；默认注入只读的全局 `web0`；最后一个窗口关闭后默认退出，托盘或 `keepAlive` 才常驻；窗口层不用 winit）；提交按卡切，0202 与 0203 合成一个；人工验收不抢前台，继续留给用户，需要前台才能验的照旧写进卡片。
- 2026-12-09 的原话：「我觉得，可以导入什么二进制模块，这个要可以配置\n要支持通配符和比较细的权限\n另外，我们尽量用rust开发，避免用c和c++，你思考一下，哪些可以用rust的crate写」。说这句时 0204 的权限委托刚写完（只有拒绝、全部允许、按来源精确匹配三种策略），用户先叫停了写代码，要讨论设计。
- 由此定下的三条，是用户的要求：一个页面能导入哪些二进制模块（插件动态库）要可配置；权限要支持通配符，要比现在细；开发尽量用 Rust，少写 C 与 C++，哪些部分能用 Rust crate 写要梳理出来。
- 2026-12-09 看了上一条的方案之后说「你修订issue，开发吧」。落成 0206（策略引擎在树内 Rust crate 里，来源通配符，规则只写允许、默认拒绝）。
- 2026-12-09 看了 0204 的汇报后连着问了三句：「我不是很理解，为什么这个不复用chrome的？」「我记得chrome浏览器可以用js自定义右键菜单，你为什么不参考它的实现？」「我们可以简单的屏蔽右键菜单吗？有需要开发者用网页自定义，可以实现吗？」。我的回答：Chrome 的界面在 `chrome/browser/ui`，比 `//content` 高一层，绑着 Views 与 Profile，拉进来裁剪就白做；能复用的（`ui::SelectFileDialog`、`ui::Clipboard`、编辑命令）都已经复用。
- 2026-12-09 的原话：「你不要搞什么开关，删除相关代码，我们要保证代码极简主义。你在/tmp clone Electron的代码，参考它实现，要跨5大平台，你思考怎么拆分crate和模块，用cfg还是什么」。我提了方案：右键菜单、JS 对话框面板、查找面板都删掉；不按平台拆，按「判定（Rust）、接 `//content`（C++）、窗口系统（一个平台一个目录，GN 选文件）」三层拆，`cfg` 只用在判定层的少量事实上，界面代码走 GN 选文件。
- 2026-12-09 的原话：「修订issue/todo，然后继续开发吧，已经完成的放到issue/done」。两个问题（删对话框与查找面板；分层规则写进总纲）都按我的建议定了，上面三条是用户的决定：代码极简主义，能不做的界面不做，也不留开关；界面层参考 Electron；按层拆而不是按平台拆；做完的卡归档到 `issue/done`。
