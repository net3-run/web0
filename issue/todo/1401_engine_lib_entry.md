# 1401 引擎库形态与 C 启动入口（dylib / static）

目标包: embed, web0_plugin_derive
目标文件: ./embed/include/web0_engine.h, ./embed/client/engine_entry.cc, ./embed/client/main.cc, ./embed/plugin/plugin_host.h, ./embed/plugin/plugin_host.cc, ./embed/BUILD.gn, ./crate/sdk/plugin_derive/src/plugin.rs
前置依赖: 0203, 0302

## 一、闭环目标

客户端内核有三种平等交付形态：可直接运行的可执行目标、供 `dylib` 模式复用的共享库 `web0_engine`、供 `static` 模式编译期直连的静态归档 `web0_engine_static`。三者共用同一个 C 启动入口 `web0_engine_run`，插件既能动态加载也能静态注册；应用插件的业务代码不改，只在插件 crate 上声明一个 `static-plugin` 特性。

## 二、核心设计与规范要求

1. `./embed/include/web0_engine.h` 只放 C99 类型与两个函数：
   - `web0_pl_main_fn` 与 `web0_plugin.h` 的 `web0_plugin_main` 同签名：`int (*)(const web0_pl_host_t*, web0_pl_plugin_t*)`。
   - `web0_engine_plugin_t { const char* name; web0_pl_main_fn entry; }`。
   - `web0_engine_cfg_t { int argc; const char* const* argv; const char* const* plugin_path_li; size_t plugin_path_len; const web0_engine_plugin_t* static_plugin_li; size_t static_plugin_len; }`；`argv` 的第一项之后是启动脚本与它的参数，入口只能是启动脚本（0208）。
   - `int web0_engine_run(const web0_engine_cfg_t* cfg)` 与 `const char* web0_engine_version(void)`。启动流程是现在的 `content::ContentMain`、单进程、平台窗口与消息循环；`main.cc` 变成薄壳，填好 `cfg` 后调用它，三形态共用一份启动逻辑。
2. 静态插件注册：`plugin_host.h/.cc` 增加 `LoadStatic(name, entry)` 与一张进程级静态表；`web0_engine_run` 在建第一个窗口之前把 `static_plugin_li` 逐条登记进表。`Load` 解析 `loadPlugin` 的名字/路径时，命中静态表就直接跳过（不是重名警告），未命中再 `base::LoadNativeLibrary` 走 0302 的路径。静态表与动态表共用 `plugin_at_`/`plugin_li_`，`Find` 与模块导入看到的是一张表；`loadPlugin` 的语义（1606）不变：仍是进程级上限，仍只决定加载什么，不决定谁能导入。
3. 静态入口由过程宏生成（`crate/sdk/plugin_derive/src/plugin.rs`）：在插件 crate 打开名为 `static-plugin` 的特性时，除原有 `web0_plugin_main` 外再导出一个 `web0_plugin_static_<插件名>`，函数体转调 `web0_plugin_main`。插件名已限定 `[a-z_][a-z0-9_]*`（0309），直接拼进标识符。用户函数一行不改；插件模板与 `crate/dev/plugin_example` 各加一行 `static-plugin = []`，静态薄壳按名字收集函数指针。
4. `embed/BUILD.gn` 新增两类目标，与 `web0_client` 共享同一份源码集：
   - `shared_library("web0_engine")`：产出 `libweb0_engine.dylib` / `libweb0_engine.so` / `web0_engine.dll`；用导出清单或 `-fvisibility=hidden` 只留 `web0_engine_run` 与 `web0_engine_version`；资源（pak、ICU 数据、V8 快照）不塞进库，由调用方随包。
   - `static_library("web0_engine_static")`：`complete_static_lib = true`（`./engine/src/build/config/compiler/BUILD.gn:2481`、`./engine/src/build/config/BUILDCONFIG.gn:603`），把 `//content`、`//v8`、`//skia`、`//web0` 的编译产物合并成自包含归档；iOS 的 framework 形态留 1103。
   - 静态归档把平台系统库与链接器标志写进 `link_flag.json`，与归档同目录：macOS 的 `Cocoa`、`Metal`、`QuartzCore`、`Security`、`IOKit` 等 framework，Linux 的 `-ldl -lpthread -lm -lrt`，Windows 的 `user32`、`gdi32`、`ole32`、`shell32`、`advapi32`、`dwmapi` 等。共享库不需要清单，它的依赖在自己的 `LC_LOAD_DYLIB`/`DT_NEEDED` 里。清单按平台固定，用最小 C 宿主链接一次验证，不靠猜。
   - `mac_app_bundle("web0")` 改为链接 `web0_engine_static`（或嵌入 `web0_engine`），bundle 结构与资源不变。
5. 符号隔离：`web0_engine` 不导出内部 C++ 符号；静态归档允许最终可执行程序用 LTO、`--gc-sections`、`-dead_strip` 做死代码消除。`complete_static_lib` 可能撞上重复的弱符号，遇到时在 GN 目标里剔除冲突的源文件，不改上游。
6. 错误处理：`web0_engine_run` 返回数值错误码（0 成功，2 参数，3 引擎启动，4 脚本），不 `abort`、不 `CHECK`；库里的异常不外抛。

## 三、测试

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0_engine web0:web0_engine_static web0:web0` 构建通过；`otool -L`/`nm -gU` 显示 `web0_engine` 只导出两个入口。
- 最小 C 宿主：`dylib` 形态加载 `libweb0_engine.dylib` 与示例插件 `libweb0_demo.dylib`，`static` 形态把 `web0_plugin_static_demo` 放进 `static_plugin_li` 并链接 `web0_engine_static.a`；两种形态各跑一个启动脚本，页面 `import { add } from 'web0:demo'` 得同一个结果，退出码都是 0。
- 插件源码对照：同一份 `crate/dev/plugin_example` 在 `dylib` 与 `static` 下都编过，业务代码零改动，只多 `static-plugin` 特性声明。
- `link_flag.json`：C 宿主只按这份清单加标志就能链接成功；少一个库时链接失败并指出缺的符号。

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
- `cargo test -p web0_plugin` 与 `./sh/clippy.sh` 通过；插件模板与 `plugin_example` 的 `static-plugin` 特性编译通过。

### 甄别记录（2026-12-12）

- 分类 **C**：要改 `embed/BUILD.gn` 与客户端入口，产出共享库/完整静态归档并实际链接验证，必须重编引擎；不是纯脚本或 Rust 包。
- 前提核对：`embed/include/web0_engine.h`、`embed/client/engine_entry.cc` 不存在，属本卡新增；`embed/BUILD.gn` 现在只有 `mac_app_bundle("web0")`，注释写明「一个 bundle、一个可执行文件，没有 framework 与 helper」，与本卡的三形态冲突，需改写；插件入口符号实际是 `web0_plugin_main`（`./embed/include/web0_plugin.h` 的 `web0_plugin_main` 声明），不是卡里原先写的 `web0_pl_main`；SDK 目前没有 `static-plugin` 特性；`base::LoadNativeLibrary` 在 `plugin_host.cc` 的 0302 路径上，静态表要接在那里。
- 依赖现状：0203、0302 已归档，本卡可开工；iOS 的 framework 形态依赖 1103，本卡只做 macOS 的 dylib/static 与可执行目标，其它平台的 `else` 分支仍只留 `web0_buildflags`。
- 修订：目标文件补上 `main.cc`、`plugin_host.h/.cc` 与过程宏 `plugin.rs`（静态注册必须落在这些文件）；把 `web0_pl_static_<名>` 改成与真实入口一致的 `web0_plugin_static_<名>`；把 `link_flag.json` 从「随产物输出」细化为按平台固定并用最小 C 宿主验证；验收写成实际 ninja 目标与两个宿主测试。
- 顺序：先加 `web0_engine.h`/`engine_entry.cc`/`plugin_host` 静态表/过程宏，再改 GN 目标与 `main.cc`，最后跑三个 ninja 目标与宿主测试；1404 的缓存布局、1405 的静态薄壳都等本卡的产物名与 `link_flag.json` 定稿。
- **甄别补记（2026-12-13 第二轮）**：全卡事实核过可直接开工：`embed/include/web0_engine.h` 与 `embed/client/engine_entry.cc` 待建属实；`mac_app_bundle("web0")` 在 `embed/BUILD.gn:697`（模板定义 `engine/src/build/config/mac/rules.gni:433`）；`web0_plugin_main` 声明实际在 `embed/include/web0_plugin.h:1118`（卡面原引 `:1187` 系 1806/1808 拆分后行号漂移，已改）；`plugin_derive/src/plugin.rs` 无 `static-plugin` 痕迹属实；静态表挂点 `plugin_host.cc:221/:228` 命中。验收需 `web0:web0_engine`/`web0_engine_static`/`web0` 三目标重编，小时级；本卡是 1405→2004→1406→1407 链的咽喉。
