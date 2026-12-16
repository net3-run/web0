# 0201 挂载、客户端目标与基线构建

目标包: embed, patch, script
目标文件: ./embed/BUILD.gn, ./embed/client/main.cc, ./embed/client/content_main_delegate.h, ./embed/client/content_main_delegate.cc, ./embed/client/browser_client.h, ./embed/client/browser_client.cc, ./embed/client/browser_main_parts.h, ./embed/client/browser_main_parts.cc, ./embed/platform/mac/application_mac.h, ./embed/platform/mac/application_mac.mm, ./embed/platform/mac/Info.plist, ./patch/rule/buildMount.js, ./script/build.js, ./issue/baseline_mac.md
前置依赖: 0103, 0104, 0105, 0106

## 一、闭环目标

`embed/` 以 `//web0` 的身份进入 Chromium 构建图，macOS 上编出客户端目标 `web0` 并留下第一份基线体积；`patch/rule/buildMount.js` 解开根构建图压在一批开关上的锁。之后的每项裁剪都以这份基线为对照组。

## 二、核心设计与规范要求

1. 挂载是文件系统层面的事，不是 GN 层面的事：GN 没有把源码根之外的目录挂成目标的机制，CEF 也明说 BUILD.gn "must be built from inside the Chromium source tree"。GN 的 `//` 解析到源码根 `engine/src`，所以目录软链建在源码根里：`engine/src/web0 -> ../../embed`，由 0103 的 `--init` 建立、每次同步之后补建。本卡不做目录搬运，不改 `//content` 的可见性。
2. 零补丁的挂载已落地：`args.gn` 末尾一行 `root_extra_deps = [ "//web0:web0" ]`，它是根 `BUILD.gn` 自己声明的参数（`./engine/src/BUILD.gn:69`），在 `group("gn_all")` 里并进 deps（`./engine/src/BUILD.gn:292`）。每次 `gn gen` 顺带检查 `embed/BUILD.gn`。构建时点名目标，不编根目标：根目标会把全仓的测试都编一遍。
3. 客户端目标 `web0`：macOS 上是 `mac_app_bundle`，一个可执行文件链接整个引擎，没有框架，也没有辅助程序。资源进 `Contents/Resources/`：一个 pak、`icudtl.dat`、V8 快照，由 `bundle_data` 带入。这几样 `//content` 只在这个目录里找，没有别的回退（`./engine/src/base/i18n/icu_util.cc:180`、`./engine/src/gin/v8_initializer.cc:165`），所以必须是 bundle。pak 的清单照 `./engine/src/content/shell/BUILD.gn:524`：去掉 shell 与测试专用的几项，`devtools` 关时不带它的两个 pak，`webrtc` 关时不带它的调试页面，UKM 的调试页面也不带，那段代码不在链接范围内。崩溃上报的处理器不在这里带：macOS 上 crashpad 到 bundle 的 `Contents/Helpers/` 下找它（`./engine/src/components/crash/core/app/crashpad_mac.mm:170`），没有框架的 bundle 怎么摆，随崩溃上报的卡定。其余平台的形态由各自的卡加：Linux 与 Windows 是 `executable`（0803、0903），Android 是 `shared_library` 加 APK（1003），iOS 是 `ios_app_bundle`（1103）。
4. 嵌入方的骨架在 `embed/client/`：入口 `main.cc`、`ContentMainDelegate`、`ContentBrowserClient` 与 `BrowserMainParts`，加上 macOS 的 `NSApplication` 子类。它只做启动与退出需要的事：找到 pak、注册应用类、交出一个 `BrowserMainParts`。单进程、退出顺序、User-Agent 与命令行从 0202 起加。两处与 content_shell 的入口不同：单可执行文件不能调 `EarlyMallocZoneRegistration()`，被沙箱的子进程要由入口引导，原因见总纲第八节第 22、25 条。
5. 构建入口 `script/build.js`：一条命令串起三步，生成 `args.gn`、用源码树自带的 `gn gen` 核对参数、调 ninja 编点名的目标。工具一律取源码树里的版本，不取 PATH 上的：
   - ninja 固定 `engine/src/third_party/ninja/ninja`。`third_party/depot_tools/ninja` 是包装脚本，找不到树内的 CIPD 版就回退到 PATH。2026-12-08 实测：从仓库根以相对路径调用它，跑的是 Homebrew 的 1.13.2，它写的 `.ninja_log` 是 v7，树内 1.12.1 写的是 v6；版本对不上时旧日志整个作废，每个目标都查不到命令行记录，几十步的增量变成 41395 步的全量。
   - 构建前清掉 `GOROOT` 与 `GOTOOLCHAIN`（见第 7 条），由脚本自己清，不要求开发者记得。
   - 不带 `--features` 时，`build.js` 与 `script/gnGen.js` 都是 `preset-full,jit`，两个入口共用一个默认值。此前 `gnGen.js` 不带参数是空特性集，会悄悄写出另一个构建目录。
   - `gn` 失败时，报告取它输出里出错的那几行，到 include 链的第一行 `See` 为止。此前取末尾 5 行，恰好是链的部分，真正的 `ERROR at` 那一行被截掉。
6. 基线先量默认构建 `preset-full,jit`，写进 `./issue/baseline_mac.md`，各平台的基线文件沿用它的口径。体积分三项：可执行文件加随包资源的裸体积、zstd 压缩后的体积、运行期文件（pak、ICU 数据、快照）各自的大小。本机实测 164.4 MB、55.8 MB、17.3 MB，Chrome 158 的单版本对照是 751.9 MB、281.0 MB。`preset-minimal` 的数字等 0403 的两个补丁落地后再补：它不含 `wasm` 与 `websocket`，这两个参数单独关掉都链接不过。
7. 环境前置两条（2026-12-08 实测）：ANGLE 编着色器要 Metal 工具链，Xcode 默认不带，`xcodebuild -downloadComponent MetalToolchain` 装上，否则报找不到 `metal`。Dawn 的 `third_party/dawn/tools/generate-sources-gn.py` 用 CIPD 的 Go 1.26.11，宿主环境若导出了别的 `GOROOT`（mise 会导出 Go 1.27 的），报 `compile: version … does not match go tool version`。
8. `patch/rule/buildMount.js` 负责解锁：桌面上 `gn gen` 求值根 `BUILD.gn` 的全部分组，`gn_all`（`./engine/src/BUILD.gn:91`）、`all_rust` 与各平台的 `all` 都无条件依赖 Chrome 目标，`issue/index.md` 第九节标成「被根构建图锁住」的开关因此锁在上游默认值。规则模块要让 `gn gen` 只求值点名的目标，做法核实后定。窄图有两处连带：GN 对没声明的参数只警告第一个，且退出码仍是 0；`gn args --list` 列的是这次求值遇到的全部 `declare_args`，窄图之后清单会变短，`script/gnGen.js` 按清单核对参数名的做法要跟着调整。
9. 它是 0104 引擎的一条普通规则模块，用最小锚点操作改根 `BUILD.gn`；幂等状态照常记在 `engine/patch_state.json`。
10. `embed/web0.gni` 与 `embed/web0_flag.gni` 由 `bun script/gnGen.js --gni` 生成，不手写。`embed/BUILD.gn` 里写 `buildflag_header("web0_buildflags")`，输入是 `web0_flag.gni`，为每个特性生成 `BUILDFLAG(WEB0_<特性名大写>)`，C++ 层与被补丁的上游文件统一用它取值。

## 三、测试

- `bun patch.js --check` 在 buildMount 规则上三态正确：未打（锚点命中）、已打（幂等重放）、漂移。
- 零补丁挂载：`bun script/gnGen.js` 写出 `args.gn` 后 `gn gen` 通过，`gn check` 对 `//web0` 的 7 个目标都无错误。只查 `//web0:web0` 不够：它不查依赖它的那个 `source_set` 的公开头文件。
- `script/build.js` 的测试：调用的 ninja 解析到 `engine/src/third_party/ninja/ninja`；`GOROOT` 与 `GOTOOLCHAIN` 不进子进程的环境。
- 默认构建编出 `web0`，启动、退出各走三遍：进程存活 20 余线程，GPU 与网络服务两个子进程起来，用系统的退出事件结束，退出码都是 0。
- 反向各一例：从 bundle 里拿掉 pak、ICU 数据、V8 快照，前两种立即中止并留下原因，第三种是子进程一起来就死。
- 加载页面要有窗口，随 0203 验证。

## 四、相对参考路径

- `../git/cef/BUILD.gn:6`
- `./engine/src/BUILD.gn:69`
- `./engine/src/BUILD.gn:91`
- `./engine/src/BUILD.gn:292`
- `./engine/src/base/i18n/icu_util.cc:180`
- `./engine/src/components/crash/core/app/crashpad_mac.mm:170`
- `./engine/src/gin/v8_initializer.cc:165`
- `./engine/src/content/shell/BUILD.gn:524`
- `./engine/src/third_party/ninja/ninja`
- `./engine/src/third_party/dawn/tools/generate-sources-gn.py`

## 五、验收标准与执行命令

- `./test.sh` 全绿；`bun patch.js --check --root ./engine/src` 返回 0。
- `bun script/build.js --features preset-full,jit` 产出 `web0`，三项体积写进 `./issue/baseline_mac.md`。
