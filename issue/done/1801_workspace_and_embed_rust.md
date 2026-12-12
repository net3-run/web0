# 1801 工作区依赖统一、嵌入 Rust crate 合并与 policy/site 复杂度优化

目标包: `Cargo.toml`, `embed/rust`, `embed/BUILD.gn`, `crate/builtin/tray`
目标文件: `Cargo.toml`, `embed/rust/core/Cargo.toml`, `embed/rust/core/src/lib.rs`, `embed/rust/core/src/cap.rs`, `embed/rust/core/src/policy.rs`, `embed/rust/core/src/origin.rs`, `embed/rust/core/src/site.rs`, `embed/rust/core/src/mime.rs`, `embed/rust/core/src/error.rs`, `embed/rust/core/src/ffi.rs`, `embed/BUILD.gn`, `crate/builtin/tray/Cargo.toml`, `crate/builtin/tray/tests/host/mod.rs`, `crate/builtin/tray/tests/tray.rs`
前置依赖: 1709

## 一、闭环目标

梳理 Rust 工作区依赖拓扑与嵌入层 Rust crate 边界，消除重复版本声明、微型 crate 胶水膨胀、高复杂度线性扫描、防御式回退，以及 1709 遗漏的 1578 行复制测试宿主：

1. 根 `Cargo.toml` 建立 `[workspace.dependencies]` 与 `[workspace.lints]`，消除同一依赖在多个成员里的版本漂移与 lint 漂移。
2. 将 `embed/rust/{cap,policy,site}` 三个微型 crate 合并为单一 `embed/rust/core`（对外单一 `rust_static_library` GN 目标），删掉 3 套重复的 `error.rs`/`ffi.rs`。
3. `Policy::allows` 从 $O(R \times A)$ 的 `Vec<Allow>` 线性扫描改为 `u64` 位掩码 + 模块名小集合；修复 `Host::Under` 与 `Host::Only` 不一致的大小写语义。
4. 压缩 `web0_site` 每次读文件的路径解析次数，删除 `mime::of` 的防御式 UTF-8 校验。
5. 将 `crate/builtin/tray/tests/host/mod.rs`（1578 行完整复制的 mock host）改为 1709 抽出的 `web0_plugin_test_host`。

## 二、核心设计与规范要求

1. **工作区依赖与 lint 统一**
   - 根 `Cargo.toml` 增加 `[workspace.dependencies]`，只收被两个以上成员使用的依赖：`serde`（当前 `crate/dev/cdp`、`crate/tool/cfg` 写 `1.0.229`，`crate/tool/engine` 写 `1.0.230`）、`serde_nt`、`sha2`（`cfg`/`engine`/`icon`）、`sonic-rs`（`cdp`/`icon` 是普通依赖，`cfg` 只在 dev 依赖里）、`thiserror`（`sysinfo`/`cdp`/`cfg`/`engine`/`icon`）、`image`（`cdp`/`icon`）、`parking_lot`（`sysinfo`/`tray`）。只被一个成员使用的依赖（`phf`、`strum`、`tar`、`ureq`、`zstd`、`resvg`、`base64`、`fastrand`、`sha1`、`libc`、`objc2*`）留在成员内，不做无收益上提。
   - 版本取各成员里的最高值，并统一 `default-features`：`serde` 在 `cdp`/`cfg` 用 `default-features = false, features = ["derive", "std"]`，`engine` 用默认特性，统一后不得引入 `std` 之外的新特性面。
   - 根 `Cargo.toml` 增加 `[workspace.lints.rust]` 与 `[workspace.lints.clippy]`，成员 `Cargo.toml` 加 `[lints] workspace = true`。`plugin_sys` 与 `embed/rust/core` 允许 `unsafe_code`（跨 C ABI），用成员级 `[lints.rust] unsafe_code = "allow"` 覆盖，不用 `#![allow]`。
2. **合并 `embed/rust/{cap,policy,site}` 为 `embed/rust/core`**
   - 目录 `embed/rust/core`，crate 名 `web0_core`，模块 `cap`、`policy`、`origin`、`site`、`mime`、`error`、`ffi`；`cap`/`policy`/`site` 各自 `pub use` 的公开类型在 `lib.rs` 汇总重导出一次（不保留 `web0_cap`/`web0_policy`/`web0_site` 三个 crate 名）。
   - `embed/BUILD.gn` 的三个 `rust_static_library("policy")`/`("cap")`/`("site")` 收口成单一 `rust_static_library("embed_core")`，`visibility` 取三者并集（`:client_core`、`:web0_client`、`:web0_client_test`、`:web0_host_test`、`:web0_plugin_host_test`、`:web0_plugin_v8_test`），不保留旧目标兼容别名。
   - C 头文件 `embed/include/web0_cap.h`、`web0_policy.h`、`web0_site.h` 保留：C++ 侧仍按三个域 include，本卡只合并 Rust 实现与 `ffi.rs` 的字符串/切片桥接工具（三份并一份）。
3. **`policy` 位掩码与大小写修复**
   - `PERM_LI` 40 项能力改为 `u64` 位掩码（第 $i$ 项是 `1 << i`）；`Compiled` 由 `allow_li: Vec<Allow>` 改为 `perm_mask: u64` + `module_all: bool` + `module_li: Vec<Box<str>>`。`Allow::All`（`*`）落成 `perm_mask = u64::MAX, module_all = true`，`Allow::Module(None)`（`plugin:*`）落成 `module_all = true`，`Allow::Module(Some(name))` 进 `module_li`——**纯 `u64` 无法表示任意模块名**，模块侧必须留名字集合。
   - `Policy::allows` 对命中 origin 的规则只做一次位测试或一次 `module_li` 线性查找（模块名集合一般 0～3 个）；`Policy::trusted` 不变。`Ask::Perm` 的名字不在 `PERM_LI`（`binary_search` 失败）时位为 0，语义与现在的 `covers` 一致。
   - `Compiled::new` 用一次遍历同时填 mask 与名字表；未知权限名（`PERM_LI.binary_search` 失败）与非法模块名（`is_module` 为假）仍返回 `Why::Name`，与现在的 `Allow::new` 行为逐条对齐。
   - `embed/rust/core/src/origin.rs` 的 `Host::Under::matches` 用 `strip_suffix` 直接比字节，而 `Pattern::new` 存的是 `to_ascii_lowercase()` 后的域名，`Host::Only` 用 `eq_ignore_ascii_case`：同一份配置里 `*.example.com` 对 `Sub.Example.COM` 是**误拒**（不是绕过）。改为按长度切出尾部（`host.len() - domain.len()`，`checked_sub` 保证 `host` 比域名长）再 `eq_ignore_ascii_case` 比字节；存的域名带前导点，边界已隐含，不再需要 `head.is_empty()` 的额外分支。
4. **`site` 路径解析与 `mime` 去防御**
   - `embed/rust/core/src/site.rs` 的 `Site::target`/`Site::within`/`file`：当前一次 `read` 走 `canonicalize(at)` → `metadata(at)` → `canonicalize(index)` → `metadata(index)` → `fs::read`，路径解析最多 3 次。改为 `within` 只 `canonicalize` 一次，随后 `File::open` + `File::metadata`（`fstat`，判定类型与大小）+ `read_to_end`，目录回落分支同样只解析一次 `index.html`。
   - TOCTOU 不能靠 std 消除（`site` 有 `#![deny(unsafe_code)]`，没有 `openat`/`O_NOFOLLOW`）；本卡的目标是**路径解析次数**，`Answer::Missing { denied }` 的取值保持现状。
   - `embed/rust/core/src/mime.rs` 的 `of`：删掉 `str::from_utf8(&lower[..len])` 分支（`ext` 来自 `Path::to_str()`，只对 ASCII 字节做 `to_ascii_lowercase`，结果必是合法 UTF-8），`EXT_LI.binary_search_by(|(one, ..)| one.as_bytes().cmp(&lower[..len]))` 直接按字节比较。
5. **`tray` 测试宿主换成 `web0_plugin_test_host`**
   - `crate/builtin/tray/tests/host/mod.rs` 整文件删除，`crate/builtin/tray/Cargo.toml` 加 dev 依赖 `web0_plugin_test_host`。
   - 这不是纯删除：两侧 helper 同名不同形（tray 的 `ValueOf` ↔ `plugin_test_host::Value`、`buf_slot(bytes)` ↔ `buf_slot(at, tag)`、tray 的 `Promise`/`PromiseAt` ↔ `plugin_test_host::Promise`/`PromiseAt`、`obj_of` 的入参形态），`tests/tray.rs` 的调用点按新 API 改写；`thrown`/`registered`/`pending_token_li`/`res_count`/`key_id` 这类 tray 专属探针若 `plugin_test_host` 没有等价物，只保留最小包装。

## 三、测试

- `policy`：`allows` 位掩码边界（第 0 项 `ar`、第 39 项 `window-management`、组合、空名）、`*` 与 `plugin:*` 与具名 `plugin:sysinfo` 三分支、`*.example.com` 对 `Sub.Example.COM` 命中。
- `site`：常规文件、目录回落 `index.html`、符号链接逃逸拒绝、`Missing { denied }` 两种取值；`mime` 的 `.HTML`/`.WASM`/无扩展名/超 `MAX_EXT`。
- `crate/builtin/tray`：集成测试全部通过，用例数不减少。
- `cargo test -p web0_core -p web0_plugin_tray -p web0_plugin_sys`（`web0_plugin_sys` 只为确认工作区改动没有波及）。

## 四、相对参考路径

- `./Cargo.toml`
- `./embed/BUILD.gn`
- `./embed/rust/cap/src/lib.rs`
- `./embed/rust/policy/src/lib.rs`
- `./embed/rust/policy/src/origin.rs`
- `./embed/rust/site/src/lib.rs`
- `./embed/rust/site/src/mime.rs`
- `./crate/builtin/tray/tests/host/mod.rs`
- `./crate/sdk/plugin_test_host/src/lib.rs`

## 五、验收标准与执行命令

- `grep -c '^\[workspace.dependencies\]' Cargo.toml` 为 1；`git grep -L '^\[lints\]' -- '*Cargo.toml'` 无输出。
- `test ! -d embed/rust/cap && test ! -d embed/rust/policy && test ! -d embed/rust/site`；`grep -c 'rust_static_library' embed/BUILD.gn` 为 1。
- `grep -c 'Vec<Allow>' embed/rust/core/src/policy.rs` 为 0；`test ! -e crate/builtin/tray/tests/host/mod.rs`。
- 命令：`cargo test -p web0_core -p web0_plugin_tray`、`./test.sh`、`./sh/clippy.sh`；`bun script/build.js web0:web0_client web0:web0_plugin_host_test`（GN 目标改名后客户端与两个测试仍可增量构建）。

### 甄别记录（2026-12-13）

- 分类 **A**：纯 Rust 重构 + GN 目标改名，本机 macOS 增量构建即可验证。
- 核验成立：根 `Cargo.toml` 只有 `[workspace]`/`[workspace.package]`/`[profile.*]`，无 `[workspace.dependencies]`、无 `[workspace.lints]`；`serde` 在 `crate/dev/cdp`/`crate/tool/cfg` 是 `1.0.229`、在 `crate/tool/engine` 是 `1.0.230`；`thiserror` 5 处、`sha2` 3 处、`serde_nt` 3 处、`sonic-rs` 3 处、`image` 2 处、`parking_lot` 2 处重复声明。
- 核验成立：`embed/BUILD.gn` 仍有 `rust_static_library("policy")`(`:28`)、`("cap")`(`:54`)、`("site")`(`:82`) 三个目标；三个 crate 各有独立的 `src/error.rs` 与 `src/ffi.rs`；`crate/builtin/tray/tests/host/mod.rs` 仍是 1578 行、自带 `ValueOf`/`Promise`/`MESSAGE` 全套 mock。
- 核验成立：`embed/rust/policy/src/lib.rs` 的 `Policy::allows`(`:151`) 是 `rule.allow_li.iter().any(|allow| allow.covers(ask))`，`Allow` 是 `enum` + `Vec`；`PERM_LI` 恰 40 项。
- 改写：审计说“`u64` 位掩码表示规则允许集合，`Rule` 不再持有 `Vec`”——`Allow::Module(Some(name))` 与 `Module(None)` 不是 `PERM_LI` 的子集（模块名任意），纯 `u64` 会丢掉 `plugin:*` 与具名模块授权，本卡改成 mask + `module_all` + `module_li` 三段式。
- 改写：审计说 `Host::Under` 有“绕过/误拒风险”——`Pattern::new`(`:173`) 已把小写化后的 `.example.com` 存下，大小写敏感只会漏匹配（误拒），不构成绕过；本卡按“误拒”修，不把它写成安全问题。
- 改写：审计说 `site` 靠 `File::open`“消除 TOCTOU”——`site` 是 `#![deny(unsafe_code)]`，没有 `openat`/`O_NOFOLLOW`，TOCTOU 消不掉；本卡只要求路径解析次数下降，`denied` 语义不变。
- 改写：审计说 `mime.rs:62-72` 的 `from_utf8` 在 62-72 行——现为 `:68-70`，本卡改为符号定位（`mime::of` 的 `from_utf8` 分支）。
- 改写：审计说 tray 测试宿主“整文件删除多余的 1500+ 行重复 mock 实现”——`plugin_test_host` 的 helper 与 tray 本地 mock 名字/形态不同（`buf_slot`/`obj_of`/`Promise`），`tests/tray.rs` 要逐处改写，本卡写明是端口而非纯删。
- 行号改符号：`policy/src/origin.rs:58` → `Host::Under::matches`；`site/src/lib.rs:110-125` → `Site::target`/`Site::within`；`mime.rs:62-72` → `mime::of`。
- 文件重叠（先后）：本卡先于 `1901`/`1902`/`1903`/`1904`/`2004`（它们都往 `embed/rust/core` 里加模块）、先于 `2009`（`embed/rust/core/src/site.rs`）、先于 `2201`/`2202`（根 `Cargo.toml` 加 `fearless_simd`）。`crate/builtin/tray/Cargo.toml` 与 `1807`/`2101` 无同文件冲突（1807 不改 tray 的 dev 依赖）。
