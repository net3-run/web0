# 1401 引擎库形态与 C 启动入口（dylib / static）

目标包: embed, web0_plugin_derive
目标文件: ./embed/include/web0_engine.h, ./embed/client/engine_entry.cc, ./embed/client/main.cc, ./embed/client/web0_engine.exports, ./embed/plugin/plugin_host.h, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_host_test.cc, ./embed/BUILD.gn, ./embed/engine_link_flags.py, ./embed/engine_static_merge.py, ./embed/test/host_dylib.c, ./embed/test/host_static.c, ./embed/test/host_static_link.py, ./embed/test/host_startup.js, ./embed/test/host_dylib.sh, ./embed/test/host_static.sh, ./crate/sdk/plugin_derive/src/plugin.rs, ./crate/sdk/plugin/src/env.rs
前置依赖: 0203, 0302

## 一、闭环目标

客户端内核有三种平等交付形态：可直接运行的可执行目标、供 `dylib` 模式复用的共享库 `web0_engine`、供 `static` 模式编译期直连的静态归档 `web0_engine_static`。三者共用同一个 C 启动入口 `web0_engine_run`，插件既能动态加载也能静态注册；应用插件的业务代码一行不改，静态入口由过程宏无条件导出。

## 二、核心设计与规范要求

1. `./embed/include/web0_engine.h` 只放 C99 类型与两个函数：
   - `web0_pl_main_fn` 与 `web0_plugin.h` 的 `web0_plugin_main` 同签名：`int (*)(const web0_pl_host_t*, web0_pl_plugin_t*)`。
   - `web0_engine_plugin_t { const char* name; web0_pl_main_fn entry; }`。
   - `web0_engine_cfg_t { int argc; const char* const* argv; const char* const* plugin_path_li; size_t plugin_path_len; const web0_engine_plugin_t* static_plugin_li; size_t static_plugin_len; }`；`argv` 的第一项之后是启动脚本与它的参数，入口只能是启动脚本（0208）。
   - `int web0_engine_run(const web0_engine_cfg_t* cfg)` 与 `const char* web0_engine_version(void)`。启动流程是现在的 `content::ContentMain`、单进程、平台窗口与消息循环；`main.cc` 变成薄壳，填好 `cfg` 后调用它，三形态共用一份启动逻辑。
2. 静态插件注册：`plugin_host.h/.cc` 增加 `LoadStatic(name, entry)` 与一张进程级静态表；`web0_engine_run` 在 `ContentMain` 之前把 `static_plugin_li` 逐条登记进表，并把 `plugin_path_li` 走一遍 0302 的加载——两者都在建第一个窗口之前，表在启动脚本读它之前是完整的。`Load` 解析 `loadPlugin` 的名字/路径时，表里已有该名就跳过（静态条目与 `cfg.plugin_path_li` 预载的都算，不是重名警告），未命中再 `base::LoadNativeLibrary` 走 0302 的路径。静态表与动态表共用 `plugin_at_`/`plugin_li_`，`Find` 与模块导入看到的是一张表；`loadPlugin` 的语义（1606）不变：仍是进程级上限，仍只决定加载什么，不决定谁能导入。
3. 静态入口由过程宏生成（`crate/sdk/plugin_derive/src/plugin.rs`）：`#[plugin]` 除原有 `web0_plugin_main` 外无条件再导出一个 `web0_plugin_static_<插件名>`，函数体转调 `web0_plugin_main`。插件名已限定 `[a-z_][a-z0-9_]*`（0309），直接拼进标识符。不挂在任何 cfg 上：cfg 读的是宏落点 crate 的特性，未声明该特性的 crate 会在调用点收 `unexpected cfg` 警告（`-D warnings` 压不掉，展开内的 allow 覆盖不到调用 span）；dylib 多一个导出符号无害，加载器只问 `web0_plugin_main`，静态薄壳按名字收集函数指针。用户函数一行不改，插件 crate 零声明。
4. `embed/BUILD.gn` 新增两类目标，与 `web0_client` 共享同一份源码集：
   - `shared_library("web0_engine")`：产出 `libweb0_engine.dylib` / `libweb0_engine.so` / `web0_engine.dll`；用导出清单或 `-fvisibility=hidden` 只留 `web0_engine_run` 与 `web0_engine_version`；资源（pak、ICU 数据、V8 快照）不塞进库，由调用方随包。
   - `static_library("web0_engine_static")`：`complete_static_lib = true`（`./engine/src/build/config/compiler/BUILD.gn:2481`、`./engine/src/build/config/BUILDCONFIG.gn:603`），把 `//content`、`//v8`、`//skia`、`//web0` 的编译产物合并成自包含归档；iOS 的 framework 形态留 1103。GN 的 `complete_static_lib` 不把 `rust_library` 并进归档，所以补一步归档动作（1401 的 `engine_static_merge.py`）：把引擎链接的每个 rlib 的对象成员（跳过 `.rmeta`）追加进交付的 `libweb0_engine_static.a` 并重建符号表，归档因此携带闭包里的全部 Rust 对象。
   - 静态归档把平台系统库与链接器标志写进 `link_flag.json`，与归档同目录：macOS 的 `Cocoa`、`Metal`、`QuartzCore`、`Security`、`IOKit` 等 framework，Linux 的 `-ldl -lpthread -lm -lrt`，Windows 的 `user32`、`gdi32`、`ole32`、`shell32`、`advapi32`、`dwmapi` 等。共享库不需要清单，它的依赖在自己的 `LC_LOAD_DYLIB`/`DT_NEEDED` 里。清单按平台固定，用最小 C 宿主链接一次验证，不靠猜；清单不依赖 cwd——随交付走的文件（`libc++.a`）相对清单所在目录，编译器、SDK、Rust 的 sysroot 用绝对路径。
   - 静态模式下的插件用引擎自己的工具链编成 rlib 链进宿主：`link_flag.json` 携带配方（`rustc` 路径、`--sysroot` 指到引擎链接的那份 `local_rustc_sysroot`、与 GN 一致的 panic 策略、过程宏与构建脚本等宿主 crate 另用的 flags），宿主 crate 用 cargo 的 host-config 分开。1405 的静态薄壳照这份配方编用户的插件。
   - `mac_app_bundle("web0")` 保持直链 `:web0_client`（`//base`、`//content/public/app` 照旧）：`web0_engine`、`web0_engine_static` 与合并、宿主动作都是按需构建的目标，客户端默认构建不为交付归档付费——引擎源文件一动的增量是 CXX+LINK+COPY_BUNDLE，2.3 GB 归档的两步只在点名构建时重跑。bundle 结构与资源不变。
5. 符号隔离：`web0_engine` 不导出内部 C++ 符号；静态归档允许最终可执行程序用 LTO、`--gc-sections`、`-dead_strip` 做死代码消除。`complete_static_lib` 可能撞上重复的弱符号，遇到时在 GN 目标里剔除冲突的源文件，不改上游。
6. 错误处理：`web0_engine_run` 返回数值错误码（0 成功，2 参数，3 引擎启动；脚本的失败沿用 1601 的应用退出码透传，不另设 4），不 `abort`、不 `CHECK`；库里的异常不外抛。

## 三、测试

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0_engine web0:web0_engine_static web0:web0` 构建通过；`otool -L`/`nm -gU` 显示 `web0_engine` 只导出两个入口。
- 最小 C 宿主：`dylib` 形态加载 `libweb0_engine.dylib`，示例插件的库（`crate/dev/plugin_example`，模块名 `demo`）由 `cfg.plugin_path_li` 预载；`static` 形态把 `web0_plugin_static_demo` 放进 `static_plugin_li`，链接自包含的 `libweb0_engine_static.a` 与按清单配方编出的插件 rlib，可执行文件不依赖任何插件或引擎动态库（`otool -L` 佐证）；两种形态各跑一个启动脚本，页面 `import { add } from 'web0:demo'` 得同一个结果，退出码都是 0。
- 插件源码对照：同一份 `crate/dev/plugin_example` 在 `dylib` 与 `static` 下都编过，业务代码与 crate 声明零改动（静态入口由宏无条件导出，无特性声明）。
- `link_flag.json`：C 宿主只按这份清单加标志就能链接成功，从任何目录跑都一样（随交付走的文件相对清单，编译器、SDK、sysroot 绝对路径）；少一个库时链接失败并指出缺的符号。

## 四、相对参考路径

- ./engine/src/build/config/BUILDCONFIG.gn:603
- ./engine/src/build/config/compiler/BUILD.gn:2481
- ./engine/src/base/native_library.h:73
- ./embed/plugin/plugin_host.cc
- ./crate/sdk/plugin_derive/src/plugin.rs
- ./embed/include/web0_plugin.h:1118

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0_engine web0:web0_engine_static web0:web0` 在 macOS 通过（全量或增量构建，按小时计）。
- 两个最小 C 宿主的启动测试都过：动态加载与静态注册各一次，页面插件调用返回值一致，退出码 0。
- `cargo test -p web0_plugin` 与 `./sh/clippy.sh` 通过；插件模板与 `plugin_example` 照原样编译通过（宏无条件导出静态入口，无需特性声明）。

### 甄别记录（2026-12-12）

- 分类 **C**：要改 `embed/BUILD.gn` 与客户端入口，产出共享库/完整静态归档并实际链接验证，必须重编引擎；不是纯脚本或 Rust 包。
- 前提核对：`embed/include/web0_engine.h`、`embed/client/engine_entry.cc` 不存在，属本卡新增；`embed/BUILD.gn` 现在只有 `mac_app_bundle("web0")`，注释写明「一个 bundle、一个可执行文件，没有 framework 与 helper」，与本卡的三形态冲突，需改写；插件入口符号实际是 `web0_plugin_main`（`./embed/include/web0_plugin.h` 的 `web0_plugin_main` 声明），不是卡里原先写的 `web0_pl_main`；SDK 目前没有 `static-plugin` 特性；`base::LoadNativeLibrary` 在 `plugin_host.cc` 的 0302 路径上，静态表要接在那里。
- 依赖现状：0203、0302 已归档，本卡可开工；iOS 的 framework 形态依赖 1103，本卡只做 macOS 的 dylib/static 与可执行目标，其它平台的 `else` 分支仍只留 `web0_buildflags`。
- 修订：目标文件补上 `main.cc`、`plugin_host.h/.cc` 与过程宏 `plugin.rs`（静态注册必须落在这些文件）；把 `web0_pl_static_<名>` 改成与真实入口一致的 `web0_plugin_static_<名>`；把 `link_flag.json` 从「随产物输出」细化为按平台固定并用最小 C 宿主验证；验收写成实际 ninja 目标与两个宿主测试。
- 顺序：先加 `web0_engine.h`/`engine_entry.cc`/`plugin_host` 静态表/过程宏，再改 GN 目标与 `main.cc`，最后跑三个 ninja 目标与宿主测试；1404 的缓存布局、1405 的静态薄壳都等本卡的产物名与 `link_flag.json` 定稿。
- **甄别补记（2026-12-13 第二轮）**：全卡事实核过可直接开工：`embed/include/web0_engine.h` 与 `embed/client/engine_entry.cc` 待建属实；`mac_app_bundle("web0")` 在 `embed/BUILD.gn:697`（模板定义 `engine/src/build/config/mac/rules.gni:433`）；`web0_plugin_main` 声明实际在 `embed/include/web0_plugin.h:1118`（卡面原引 `:1187` 系 1806/1808 拆分后行号漂移，已改）；`plugin_derive/src/plugin.rs` 无 `static-plugin` 痕迹属实；静态表挂点 `plugin_host.cc:221/:228` 命中。验收需 `web0:web0_engine`/`web0_engine_static`/`web0` 三目标重编，小时级；本卡是 1405→2004→1406→1407 链的咽喉。

### 实现记录（2026-12-17）

#### 落点

- `embed/include/web0_engine.h`（新增）：C99 边界。`web0_pl_main_fn`（与 `web0_plugin_main` 同签名）、`web0_engine_plugin_t {name, entry}`、`web0_engine_cfg_t {argc, argv, plugin_path_li, plugin_path_len, static_plugin_li, static_plugin_len}`、`web0_engine_run`、`web0_engine_version`；`WEB0_ENGINE_EXPORT` 为 `__attribute__((visibility("default")))`，随 `-fvisibility=hidden`（全局默认开）与导出清单双保险。
- `embed/client/engine_entry.cc`（新增）：`web0_engine_run` 在全局作用域定义（头文件 `extern "C"` 声明的是全局符号）。cfg 校验失败答 2；mac 沙箱子进程段沿用原 `main.cc` 的 `SeatbeltExecServer` 流程，失败答 3（不再 `abort`）；静态插件逐条 `PluginHost::LoadStatic`、`plugin_path_li` 走一次 `PluginHost::Load`（0302 路径，`config_dir` 空，路径须绝对或相对进程工作目录），都在 `content::ContentMain` 之前；`web0_engine_version` 用 `base::NoDestructor<std::string>` 承 `web0::ClientVersion()`（消 `-Wexit-time-destructors`）。
- `embed/client/main.cc`：12 行薄壳，填 cfg 后调 `web0_engine_run`；原沙箱段整体移入 engine_entry.cc。三形态共用同一份启动逻辑。
- `embed/plugin/plugin_host.h/.cc`：新增 `PluginMainFn` 别名、`LoadStatic(name, entry)` 与私有 `LoadEntry(built, entry, from)`——把原 `Load` 循环里「调入口、验 ABI/名字、跑 register_fn、入表」的公共段抽出，静态与动态两条路径共用；静态条目 `library == nullptr`，与动态条目共用 `plugin_at_`/`plugin_li_`，`Find` 与模块导入看到一张表。`Load` 循环在 `IsReservedName` 之后加早跳：表里已有该名即 INFO 跳过、不加载库（静态条目与 cfg 预载路径统一走这里）；模块名与表冲突的拒绝保留在 `LoadEntry`（原「a plugin of that name is already loaded」警告仍在）。
- `crate/sdk/plugin_derive/src/plugin.rs`：`#[plugin]` 展开末尾、`web0_plugin_main` 之外无条件再发 `web0_plugin_static_<名>`（名字经 0309 校验直接拼标识符），函数体转调 `web0_plugin_main`，不带 cfg、不带 allow。第一版曾挂 `#[cfg(feature = "static-plugin")]` 并在夹具里加 crate 级 `#![allow(unexpected_cfgs)]` 压警告，返工时改为无条件导出：cfg 读的是宏落点 crate 的特性，宏自己无法点名，未声明该特性的 crate 在**调用点**收警告（`-D warnings` 压不掉），展开内的 allow 覆盖不到那个 span——夹具里的 allow 违反「禁用 allow 绕过警告」的规矩，随 cfg 一起删。本仓 4 处 `unexpected cfg` 警告（`app/sysinfo`、`tray`、SDK 两个测试文件）随之消失，clippy 零警告。dylib 形态多出的导出符号 `web0_plugin_static_<名>` 由加载器闲置（它只问 `web0_plugin_main`），nm 佐证。
- `crate/sdk/plugin/i18n/zh/README.md`：「静态形态」一节按无条件导出重写（入口是什么、不用声明特性、静态插件要用引擎的工具链与清单配方编，交付归档名改准为 `libweb0_engine_static.a`）；在 crate 目录跑 `bun x mdt` 重新生成 `README.md`，语言导航徽章与 README.mdt 由 `sh/readme.js` 维护。
- `crate/dev/plugin_example/Cargo.toml`、`template/plugin/Cargo.toml`：第一版加的 `[features] static-plugin = []` 已删，crate 照原样。`web0_plugin_example` 在 dylib 形态（默认工具链，cdylib 同时导出 `_web0_plugin_main` 与 `_web0_plugin_static_demo`）与 static 形态（树内 rustc，rlib）都编过。
- `embed/BUILD.gn`：`web0_client` 并入 `client/engine_entry.cc` 与 `//sandbox/mac:seatbelt`（mac 分支，原 bundle 直依赖随之上移）；mac 分支新增 `shared_library("web0_engine")`（`-Wl,-exported_symbols_list` + `client/web0_engine.exports`）、`static_library("web0_engine_static")`（`complete_static_lib = true` 并剔除 `//build/config/compiler:thin_archive`，见 compiler/BUILD.gn:2471 注释的要求；GN 的 alink 产物在 `obj/web0/`）、`action("web0_engine_link_flags")`、`action("web0_engine_static_merge")`（交付归档，`$root_out_dir/libweb0_engine_static.a`）、`executable("web0_engine_host_dylib")`、`action("web0_engine_host_static")`；`mac_app_bundle("web0")` 保持直链 `:web0_client`、`//base`、`//content/public/app`——交付归档是按需目标，客户端默认构建不碰它。GN 的 action deps 是顺序依赖（ninja 的 harddeps），不触发重跑——merge 与宿主 action 把真正读的文件（归档、清单、插件的 Cargo.toml）声明进 `inputs`，否则引擎一变交付归档就悄悄过期。
- 新增测试件：`embed/test/host_dylib.c`、`embed/test/host_static.c`、`embed/test/host_static_link.py`、`embed/test/host_startup.js`、`embed/test/host_dylib.sh`、`embed/test/host_static.sh`、`embed/client/web0_engine.exports`、`embed/engine_link_flags.py`、`embed/engine_static_merge.py`。

#### 清单与宿主的过期防线：depfile

ninja 只认声明的 `inputs`，而两类真正决定清单与宿主生死的输入 GN 声明不了，各补一个 depfile（上游先例：`build/nocompile.gni`、`toolchain/gcc_toolchain.gni:322`）。GN 给 action 写的 ninja 边只有 `depfile = …`，没有 `deps` 规则——这种边 ninja 不把依赖持久化进依赖表（`ninja -t deps` 查不到），文件留在盘上，每次扫描重读一遍，上面的过期与否全靠它当轮重读。归档时用行为复核过两次：构建树收敛后碰 `web0_engine_static.ninja`，干跑只有链接清单一个动作；碰插件的 `lib.rs`，只有宿主一个动作；时间戳改回去都是无事可做。

- `web0_engine_link_flags` 读的三个 ninja 文件是 gn 写的，gn 不允许声明成 inputs，output 在 ninja 就跳过——改 `args.gn`、增删 rust crate，或依赖调整改写 `web0_engine_static.ninja` 的吸收集合，都会让清单过期。action 声明 `depfile = $target_gen_dir/web0_engine_link_flags.d`，脚本把读过的三个文件（链接边、toolchain、`web0_engine_static.ninja`）写进去；gn 只在内容变化时重写 ninja 文件，所以清单不会每次构建都重跑。depfile 的路径按 ninja 的语法转义（`$ `、`$:`、`$$`），清单里的 token 同样按转义先切后还原（`edge_tokens` 逐字符扫描，含空格的 SDK 路径保持一个 token），两个变换各有 `--self-test` 断言。
- `web0_engine_host_static` 的插件 `.rs` 源码 ninja 看不见，改插件业务代码 action 会跳过、`host_static.sh` 测到旧宿主。脚本跑完 cargo 后，从 cargo 自己写的 make 格式 dep-info（`plugin_cargo/<triple>/debug/` 与 `plugin_cargo/debug/` 下的 `*.d`，顶层的 `libweb0_plugin_example.d` 一份就列出整个闭包的源码路径；`.fingerprint` 下同名文件是二进制格式，不可用）按 make 的转义（`\ `）解析，收集全部 `.rs`，连同 `Cargo.toml`、向上找到的 `Cargo.lock` 按 ninja 转义写进 depfile。部分 `.d` 写相对路径（相对 workspace 根），逐个按候选根解析成存在的绝对路径，解析不出的一律不进 depfile——depfile 里出现不存在的文件会让 ninja 永远重跑。验证：`add` 改成 `a + b + 1` → `ACTION //web0:web0_engine_host_static` 重跑 → 宿主按 6 答题、`host_startup.js` 断言 5 失败退出码 1；改回 → 重跑 → 退出码 0；再构建 → `ninja: no work to do`（无源码变化不重跑）。
- 宿主 action 的 `inputs` 补上 `link_flag.json`（返工单 3）：链接边一变清单重写后，宿主随之重链，不再用旧清单。

#### 静态表的单元测试

`embed/plugin/plugin_host_test.cc` 原来对 `LoadStatic`、静态入表与 `Load` 早跳零覆盖，补四个用例（harness 是三个本地假 entry：填 `abi_version`/`struct_size`/`plugin_name`/`register_fn` 的 C 函数，`FakeDemoEntry` 经宿主表登记一个 `add`，不需要真库；注册的调用经 `PluginHostTable()` 路由到进程宿主，所以「静态先入、库被拒」的反序在一个本地 `PluginHost` 实例里做——假 entry 不调宿主表，本地实例可注册、可销毁，用例自收尾）：

- `PluginHost.AStaticEntryJoinsTheTable`：`LoadStatic("demo", …)` 后 `Find("demo")` 非空、`library == nullptr`、`fn_li` 一条 `add`、进程表恰好 +1。
- `PluginHost.AStaticNameIsLoadedOnce`：用例自己先登记 `"demo"`（单跑 `--gtest_filter` 也过，不依赖前一个用例留下的表），再先 `Load` 同名路径、后又一次 `LoadStatic`，覆盖 `Load` 的早跳与 `LoadStatic` 的拒绝两条路径，表仍是原条目。
- `PluginHost.AStaticEntryOfAReservedNameIsRefused`：宿主声明 `"foo"`、自报 `"window"`，两个名字都不入表。
- `PluginHost.AStaticEntryAndALibraryShareOneTable`：先 `web0_example.so` 后 `LoadStatic("example", …)`，静态被拒、库条目不变；再反序（本地实例），库被 `LoadEntry` 按名拒绝、不入表，进程表纹丝未动。

#### ThinLTO 与自包含归档

`args.gn` 是 official + `symbol_level=0`，`compiler.gni:91` 的 `use_thin_lto` 在 mac 上为真，编译命令带 `-flto=thin -fsplit-lto-unit`（见 out 目录 toolchain.ninja），全部 `.o` 是 LLVM IR bitcode（`file(1)` 证实）。实测：系统 Apple clang 21（libLTO 读 summary ≤12）链不了这份位码——`Invalid summary version 14` 后段错误；只有树内 clang（LLVM 24）+ `-flto=thin -fuse-ld=lld` 能链。`complete_static_lib` 的 alink 归档 29570 个成员、2.3 GB，全是 `.o`、无 rlib 嵌套（GN 把非 complete 的静态库当 source_set 吸收进对象）；但 GN 不把 `rust_library` 并进归档，所以补一步归档动作 `engine_static_merge.py`：llvm-ar 逐个解包引擎链接的 198 个 rlib 的对象成员（348 个 `.o`，跳过 `lib.rmeta`/`.rmeta`——每个 rlib 的元数据同名，成员名带 crate 哈希不重名），追加进 alink 归档并重建符号表，交付 `libweb0_engine_static.a` **29918 个成员、2.4 GB**。试过 `libtool -static` 直并：它不展开这份大归档且把 `.rmeta` 一并收录，弃用。合并后引擎侧没有独立 rlib 清单；客户端直链自己的对象与 GN rlib（thin 归档按需取成员），与交付归档互不相干——归档吸收与否由 `alink` 的输入集合裁决（见下）。

#### 静态形态的插件：引擎工具链配方

staticlib 直链的根因（cargo std 与 GN `local_rustc_sysroot` 的 std 双份强符号冲突，`rust_eh_personality` 等）按返工单的路子解：静态模式插件用**引擎自己的 Rust 工具链**编成 rlib——`third_party/rust-toolchain/bin/rustc`（1.102.0-nightly b8794ab3b，与 GN 同一个二进制），目标 crate 的 rustflags 为 `--sysroot=<out>/local_rustc_sysroot -Zunstable-options -Cpanic=immediate-abort -Clinker=<树内 clang++> -Clink-arg=-fuse-ld=lld -Clink-arg=-flto=thin`（分配器垫片符号带 crate 哈希，必须用 GN 编的那份 std；panic 策略与 GN 一致；那份 std 是 bitcode，链接器必须树内 clang + lld）；宿主 crate（过程宏、构建脚本）用 cargo 的 host-config 另给一套 flags（`-Zhost-config -Ztarget-applies-to-host --config 'unstable.host-config=true' --config 'unstable.target-applies-to-host=false' --config 'host.rustflags=[…工具链 sysroot…]'`，`local_rustc_sysroot` 里没有 `proc_macro`）。仓库 `.cargo/config.toml` 强制 `build-std`，树内 rustc 编 `compiler_builtins` 报 `no libcall available for fma`，所以 cargo 必须在仓库之外的目录跑（配置按 cwd 向上找），`--manifest-path` 指回仓库、`--target-dir` 指到构建目录下的 `plugin_cargo/`。显式 `--target aarch64-apple-darwin` 让目标与宿主产物分目录：目标闭包的 rlib（示例插件 9 个包）全在 `aarch64-apple-darwin/debug/` 下，proc-macro 一概留在 `debug/`，按 `cargo build --message-format=json` 的 compiler artifacts 过滤，不 glob。链接顺序：宿主对象、插件 rlib、交付归档、`libc++.a`、framework、系统库——不带引擎的任何 rlib。配方写进 `link_flag.json` 的 `rust` 段（rustc、两套 rustflags、triple、两个 sysroot），1405 照它编用户的插件。

#### link_flag.json：内容、cwd 无关、验证

清单由 `engine_link_flags.py` 从 app 可执行的 ninja 链接边提取（ldflags 31 条、frameworks 51+weak 1、系统库 7、`libc++.a`），零手写。bundle 直链后边里混着一串 thin 归档（`libbase.a` 等），清单里只留交付归档没吸收的：脚本读 `web0_engine_static.ninja` 的 `alink` 输入当吸收集合，候选归档用 llvm-ar 列 thin 成员路径，成员全在集合里的不列——`libc++.a` 的对象不在闭包归档里，是唯一留下的；脚本同时按 ninja 转义（`$ `、`$:`、`$$`）先切后还原，并在 ` | `/` || ` 处截断只取显式输入。路径两条规矩：随交付走的文件相对清单所在目录（`libc++.a`），编译器、SDK（`-isysroot`/`-L`/`-F` 的值）、Rust 的两个 sysroot、树内 rustc 用绝对路径——链接脚本 `host_static_link.py` 从任何 cwd 跑都一样（宿主编译的 SDK 也取自清单的 `-isysroot`，不再问 `xcrun`）。静态宿主链接产出 245 MB 可执行（约 2 分钟），`otool -L` 除系统框架与 `/usr/lib` 外零依赖——插件与引擎全部静态在内。反向验证：`lib_li` 去掉 `c++abi` → `__cxa_begin_catch`、`__cxa_guard_acquire` 未定义；去掉 `sandbox` → `sandbox_create_params`；去掉 `resolv` → `res_9_getservers`。frameworks 由 rust rlib 的 autolink 兜底，去掉 `CoreFoundation` 仍能链接——清单保持与 app 实际链接一致，多列无害。最小交付集：交付归档 + `libc++.a` + 清单（运行另需资源随包：`web0.pak`、`icudtl.dat`、V8 快照）。

#### 增量构建代价

bundle 回到直链后，日常构建（`bun script/build.js`，只建 `web0:web0`）不为交付归档付费。改动 `embed/client/engine_entry.cc`（web0_client 源文件）触发 CXX、bundle LINK、COPY_BUNDLE 三步；归档两步（AR 2.3 GB 重写 + merge）只属于按需目标。实测（`.ninja_log` 的边计时，`/usr/bin/time -p` 报 wall；测时机器有外部负载约 39）：

- 触 `embed/client/engine_entry.cc`，默认目标：CXX 0.6 秒 + LINK 43.6 秒 + COPY_BUNDLE 0.02 秒，wall 60.2 秒。
- 只动 `embed/client/main.cc`，默认目标：CXX 0.2 秒 + LINK 34.2 秒 + COPY_BUNDLE 0.01 秒，wall 54.9 秒。
- 对照（返工前的口径）：bundle 链交付归档时，触碰 `engine_entry.cc` 后默认目标共 96 秒，其中 AR 重写归档 37.4 秒、LINK 30.6 秒——直链把 AR 这一步移出了日常回环。
- 归档前协调者复测（`.ninja_log` 的边计时，同样有外部负载，负载均值 21–73）：触碰 `engine_entry.cc` 共 73 秒（LINK 40.6 秒，无 AR 步）；只动 `main.cc` 共 82 秒（LINK 52.0 秒）。
- 归档后负载降到 15–18 时又测一次：触碰 `engine_entry.cc` 是 CXX 3.1 秒 + LINK 39.9 秒，wall 56 秒；只动 `main.cc` 是 LINK 39.9 秒，wall 57 秒。AR 步在三次复测里都没有出现；剩下的时间在链接本身，随负载在 30–52 秒之间波动。

按需侧（点名构建 `web0:web0_engine_static` 与两个宿主时才发生）：AR 2.3 GB 重写、merge、245 MB 静态宿主链接，与返工前一致。

#### 验证与门禁

- 五目标构建 `web0_engine`、`web0_engine_static`、`web0_engine_host_dylib`、`web0_engine_host_static`、`web0` 收敛到 no work；`libweb0_engine.dylib`（153 MB）`nm -gU` 恰好两个符号 `_web0_engine_run`、`_web0_engine_version`。
- 两个宿主各跑 `embed/test/host_startup.js`：dylib 形态（`cfg.plugin_path_li` 预载插件库 → 脚本 `loadPlugin(['demo'])` 早跳 → `import` → `exit(0)`）退出码 0；static 形态（`static_plugin_li` 注册 32 个函数、1 个资源类型 → `loadPlugin` 早跳 → 同一结果）退出码 0，`otool -L` 无插件与引擎的动态库。
- 四个 C++ 测试目标全部 `SUCCESS: all tests passed`、退出码 0：web0_client_test 12 例、web0_plugin_host_test 139 例（含四个静态表新用例）、web0_host_test 22 例、web0_plugin_v8_test 34 例。`web0.app` 冒烟 `--test`（loadPlugin example → `add(2,3)===5`）退出码 0——bundle 直链同一份 `web0_client`，可执行形态同源。
- `cargo test -p web0_plugin` 123+23 通过；`cargo test -p web0_plugin --no-default-features` 5+1+22 通过（`env.rs` 的 host 表项按特性门住后无告警，`cargo build -p web0_plugin_example` 零 warning）；`cargo test -p web0_plugin_derive` 15+3+0 通过（trybuild 夹具的 crate 级 allow 已删，`.stderr` 无需重生）；`./sh/clippy.sh` 通过且 `grep -c '^warning'` 为 0；`cargo +nightly fmt --check` 干净；`gn check //web0` OK；`bun tool/issuePlanCheck.js`、`issueRefCheck.js`、`featureMatrixCheck.js` 全过。
- 错误码词汇按二.6 落了 0/2/3；「4 脚本」在边界不产生——脚本失败走 1601 的退出路径（应用退出码 1），`web0_engine_run` 原样返回 `ContentMain` 的退出码，头文件按此成文。`WEB0_ENGINE_EXPORT` 的 Windows 三分支（impl 导出、static 空、dllimport）在头文件落好并注明 1401 只构建验证了 mac。
- 归档前协调者复跑全部门禁：`./sh/clippy.sh` 退出 0 且零警告；五目标收敛；dylib 恰好两个导出；交付归档 29918 个成员、2,375,294,296 字节；两个宿主退出 0，`cargo build -p web0_plugin_example` 零告警；四个 C++ 测试全过，`PluginHost.AStaticNameIsLoadedOnce` 单跑也过；冒烟退出 0；两个脚本的 `--self-test` 通过；从 `/tmp` 做静态链接 78 秒，产物连 `web0.pak`、`icudtl.dat`、`v8_context_snapshot.arm64.bin` 一起运行退出 0；`RUSTC_WRAPPER= ./test.sh` bun 169 + cargo 341；`cargo +nightly fmt --check`、三个校验、`gn check //web0:web0_client` 全过；`embed/` 下无 `__pycache__`，`engine/src` 相对上游只有 25 条补丁。
