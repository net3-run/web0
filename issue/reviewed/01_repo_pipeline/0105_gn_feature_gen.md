# 0105 特性到 build_key 与 args.gn 生成器

目标包: script, blink-sys
目标文件: ./script/featureTable.js, ./script/gnGen.js, ./script/gnGen.test.js, ./script/build_key_vector.json, ./embed/blink_wv.gni, ./embed/blink_wv_flag.gni, ./crate/blink_sys/src/build_key.rs, ./crate/blink_sys/tests/build_key.rs
前置依赖: 0101, 0102

## 一、闭环目标

把 Cargo 原子特性翻译成 Chromium 的 `args.gn`，并给每个特性组合算出确定性 `build_key`。JS 与 Rust 各实现一份 `build_key`，共用同一组测试向量，保证 `script/gnGen.js` 与 `blink-sys/build.rs`（0301 落地）永远算出同一个值。

## 二、核心设计与规范要求

1. `script/featureTable.js` 是特性的唯一数据源，后续卡片往里追加映射。每项的字段：
   - `feature`、`tier`（`TIER_CORE` / `TIER_A` / `TIER_B` / `TIER_C` / `TIER_RUN` 数值常量）、`card_li`（与 `issue/index.md` 特性表的负责卡列一致）、`module`（Tier B / C 的补丁模块）、`is_preset`、`is_ios_ban`、`arg_li`。
   - `arg_li` 的一项有四种写法：`{ name }` 两种状态都写 `name = <特性>`；`{ name, neg: true }` 写反值；`{ name, on }` 只在特性开启时写，关闭时留给上游默认；`{ name, off }` 只在关闭时写。`on` 与 `off` 可以同在一个参数里。
   - 任何写法都可以带 `no_os_li`：列出的 `target_os` 上不写这个参数，上游在该平台的默认值成立。
   - `LINK_LI` 登记跨特性的规则：`feature`（或其反面，`neg`）与 `with` 同时成立时追加参数。
   - 预设成员与特性蕴含不在这里重复：生成器读 `crate/blink_sys/Cargo.toml` 的 `[features]` 做传递展开。
2. `tool/featureMatrixCheck.js` 追加三项对账：表的特性名与 `Cargo.toml` 完全一致（预设没有负责卡）；表的负责卡与 `issue/index.md` 特性表一致；`embed/blink_wv.gni` 与 `embed/blink_wv_flag.gni` 跟按表重新生成的内容逐字节相同。
3. `embed/blink_wv.gni` 由 `bun script/gnGen.js --gni` 生成：每个非预设特性一个 `declare_args` 变量 `blink_wv_<特性名>`，`-` 换成 `_`。文件只放 `declare_args`，被补丁的上游文件用 `import("//blink_webview/blink_wv.gni")` 取值。
   `embed/blink_wv_flag.gni` 由同一条命令生成：`blink_wv_flag_li` 每个特性一条 `"BLINK_WV_<特性名大写>=$blink_wv_<特性名>"`，是 `embed/BUILD.gn` 里 `buildflag_header()` 的输入。
4. `build_key`：`<chromium_ver>-<target_triple>-<link_mode>-<sha256_12>`。`<chromium_ver>` 取 `engine/chromium.ver`；参与散列的特性是全部激活特性去掉预设、`static`、`dynamic`、`macos-private-api`，去重排序后以逗号连接求 SHA-256，取前 12 位十六进制。Rust 侧在 `crate/blink_sys/src/build_key.rs`，以 `pub mod` 暴露，`build.rs` 之后通过 `#[path]` 复用同一个文件；依赖 `sha2`。
5. 测试向量存 `script/build_key_vector.json`，每条列出 `chromium_ver`、`target_triple`、`link_mode`、乱序的特性列表与期望的 `build_key`，覆盖 5 平台、乱序与重复、预设嵌套、空特性集。期望值由系统的 `shasum -a 256` 独立算出，JS 与 Rust 测试都读它。
6. `args.gn` 由六部分拼成：
   - 固定基线：`is_official_build = true`、`is_component_build = false`、`symbol_level = 0`、`blink_symbol_level = 0`、`v8_symbol_level = 0`、`chrome_pgo_phase = 0`、`dcheck_always_on = false`、`treat_warnings_as_errors = false`。official 构建会自动改写 `chrome_pgo_phase`，非 official 的 Chromium 构建默认开 `dcheck_always_on`，必须显式写出。0401 再把基线迁到 `script/baseGn.js` 并补齐。
   - 目标：`target_os` 与 `target_cpu`，由 Rust 三元组换算。
   - 上游参数：按特性表逐项翻译，再套 `LINK_LI`。
   - 永久剔除清单：来自 0401 的 `script/baseGn.js`，基线常量 `BASE_LI` 也迁到了那里。
   - 链接模式与全部 `blink_wv_*` 变量。编译器缓存在 `PATH` 上探测到 `sccache` 或 `ccache` 时写 `cc_wrapper`，它与 `use_remoteexec` 互斥；`--cc-wrapper <name>` 指定，`--no-cc-wrapper` 不写。
   - 挂载：末尾一行 `root_extra_deps = [ "//blink_webview:blink_webview" ]`，是根 `BUILD.gn` 自己声明的参数，见第 15 条。
7. 链接模式的结论与原卡不同，按上游事实修正：
   - `-ffunction-sections -fdata-sections` 不是 GN 参数，上游在非 Apple 平台的优化构建里固定开启，Apple 平台走 `-dead_strip`。
   - `use_thin_lto` 在 official 构建下默认为 true。静态库由宿主做最终链接，归档里的 LTO bitcode 要求宿主配同样的 LTO 链接器，所以 `static` 显式写 `use_thin_lto = false`，产物是普通目标码。
   - `dynamic` 由 GN 做最终链接，写 `use_thin_lto = true`；隐藏符号只导出 `blink_wv_*` 是 `embed/BUILD.gn` 的 config，不是参数。
   - 链接模式就是特性：`--link dynamic` 等于把 `dynamic` 加进特性，两者同开时 `dynamic` 优先。
8. 平台约束在生成前执行：目标是 iOS 而激活特性含 `jit` 或 `dynamic`，以数值错误码终止，`jit-baseline` 蕴含 `jit` 所以一并被拒。`wasm` 开启而没有 TurboFan（`jit` 关，或 `jit-baseline` 开）时自动加 `v8_enable_drumbrake = true`，否则 `v8/gni/v8.gni:375` 与 `:398` 两条断言失败。
9. `jit` 只写 `v8_enable_lite_mode`，`jit-baseline` 只写 `v8_enable_turbofan = false`；`v8_jitless`、`v8_enable_sparkplug`、`v8_enable_maglev` 由上游推导，生成器从不输出。
10. 只输出 161 仍存在的参数：`use_jumbo_build` 与 `use_goma` 已移除。写出 `args.gn` 之后做一次真实核对：`gn` 优先取源码树自带的 `engine/src/third_party/depot_tools/gn`，没有再找 `PATH`。先 `gn gen` 输出目录，`gn args --list` 只回答已生成过的目录，而生成本来就是构建的第一步；再取已声明的参数名逐一核对，对不上或 `gn gen` 失败都以数值错误码退出。`blink_wv_*` 除外：它们声明在 `embed/blink_wv.gni`，只有 `embed/BUILD.gn` 导入它。这条核对只回答参数名是否声明；GN 对设了却没有目标读取的参数只在 `gn gen` 的输出里提示第一个，退出码仍是 0，参数有没有生效要用 `gn args --list` 与构建图来验。
11. 退出码：`1` 未知选项或缺值，`2` 未知目标三元组，`3` 未登记的特性，`4` iOS 拒绝，`5` `gn gen` 失败，或 `gn` 不认可某个参数。
12. `--dry-run` 只打印 `build_key` 与 `args.gn`；否则写入 `engine/out/<build_key>/args.gn`。参数：`--target <triple>`（默认主机）、`--link static|dynamic`、`--features <逗号分隔>`（默认 `static`）、`--ver <tag>`、`--out <dir>`、`--src <dir>`。
13. 严格遵守 `./skill/js.md` 与 `./skill/rust.md`。
14. 源码同步后的实测（2026-12-08）：`preset-full,jit,wasm,webnn,built-in-ai` 的 `args.gn` 经树内的 `gn gen` 3.8 秒通过，1265 个已声明参数覆盖规划引用的全部上游参数名。
15. 嵌入层挂进构建图不需要补丁：根 `BUILD.gn` 的 `declare_args` 里有 `root_extra_deps`，`args.gn` 把 `embed/BUILD.gn` 的组 `//blink_webview:blink_webview` 填进去即可。根构建图因此每次 `gn gen` 都检查嵌入层；构建时仍点名目标，根目标会把全仓的测试都编一遍。

## 三、测试

- `script/gnGen.test.js`：
   - 乱序与重复的特性得到相同 `build_key`，逐条等于向量文件。
   - 预设与蕴含从 `Cargo.toml` 展开，预设不拉 `jit`。
   - 11 个目标三元组换算，未知三元组被拒。
   - 基线、目标、每个特性一条 `blink_wv_*`、预设不出现在 `args.gn`。
   - 无 `jit` 加 `wasm`、`jit-baseline` 加 `wasm` 出现 DrumBrake；`jit` 开加 `wasm` 不出现；三个派生参数从不输出。
   - 参数的四种写法各一例，含 `no_os_li` 与按平台生效的剔除项；`static` 与 `dynamic` 的 ThinLTO 与各自变量。
   - 5 平台的 `args.gn` 快照；`--gni` 输出与 `embed/blink_wv.gni`、`embed/blink_wv_flag.gni` 逐字节一致；任何特性组合都带基线、剔除清单与挂载行。
   - 命令行：iOS 拒绝三种输入、各类错误码、写出路径与 `cc_wrapper`、`gn` 桩程序认可、不认可与 `gn gen` 失败三种结果。
- `tool/check.test.js`：对账的各项，各一例通过、一例报错。
- `crate/blink_sys/tests/build_key.rs` 读同一份向量，用 `sonic-rs` 解析，断言 Rust 与 JS 的结果逐条相同。

## 四、相对参考路径

- `./engine/src/v8/gni/v8.gni:116`
- `./engine/src/v8/gni/v8.gni:373`
- `./engine/src/v8/gni/v8.gni:375`
- `./engine/src/v8/gni/v8.gni:398`
- `./engine/src/v8/BUILD.gn:497`
- `./engine/src/v8/BUILD.gn:745`
- `./engine/src/build/config/compiler/pgo/pgo.gni:26`
- `./engine/src/build/config/compiler/compiler.gni:91`
- `./engine/src/build/config/compiler/BUILD.gn:2700`
- `./engine/src/build/toolchain/cc_wrapper.gni:34`
- `./engine/src/BUILD.gn:69`

## 五、验收标准与执行命令

- `bun test script/`、`bun test tool/` 全绿，`./test.sh` 全绿。
- `bun tool/featureMatrixCheck.js` 报错为 `0`。
- `bun script/gnGen.js --target aarch64-apple-darwin --link static --features preset-minimal --dry-run` 输出完整 `args.gn` 与 `build_key`，其中 `build_key` 是 `161.0.8207.0-aarch64-apple-darwin-static-1e919d12ed29`。
