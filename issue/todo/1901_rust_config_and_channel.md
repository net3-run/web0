# 1901 将 config.cc 的启动参数解析与 host_channel.cc 迁移至 Rust

目标包: `embed/rust/core`, `embed/client`, `embed/plugin`, `embed/BUILD.gn`
目标文件: `embed/rust/core/src/argv.rs`, `embed/rust/core/src/host_channel.rs`, `embed/rust/core/src/ffi.rs`, `embed/client/config.cc`, `embed/client/config.h`, `embed/plugin/host_channel.cc`, `embed/plugin/host_channel.h`, `embed/BUILD.gn`
前置依赖: 1801

## 一、闭环目标

`embed/client/config.cc`（424 行）不是配置文件解析器：`LoadConfig` 解析进程命令行（`--test`、入口脚本、位置参数）、用 `base::FilePath` 解析入口路径、调用 `Site::Open` 与 `Policy::Build`，`Config` 自身持有 `GURL`、`unique_ptr<Site>` 与 `NativeWindowOptions`。它与 `crate/tool/cfg` 的 `app.toml` 打包清单没有共享模型，不构成重复配置源。

`embed/plugin/host_channel.cc`（79 行）是纯消息体积校验、JSON 字符串转义与 base64 帧封装，零 V8/Chromium 耦合。

本卡只迁移两段真正无 Chromium 类型依赖的逻辑：

1. 命令行的开关扫描与入口路径选择（`TakeSwitch`、`SwitchPrefixLen`、`IsScriptText`、`EntryPath`、`DefaultEntry`）；
2. `host_channel.cc` 的 `CheckHostMessage`、`ScriptOfHostMessage`、`DecodeHostMessage`。

`Config` 的公开 API、`GURL`/`Site`/`Policy`/`ClientName` 的持有与加锁语义仍留在 C++。

## 二、核心设计与规范要求

1. **新 crate 与 GN 边界**
   - `embed/rust/core` 同时是 cargo workspace 成员与 GN `rust_static_library`，沿用 `cap`/`policy`/`site` 的形状：`#![deny(unsafe_code)]`，FFI 集中在 `ffi.rs` 并以模块级 `allow(unsafe_code)` 隔离；`Text` 用指针加长度，不跨边界传 `String`。
   - GN 目标名用 `embed_core`：`embed/BUILD.gn` 里 `web0_core` 已被 C++ `source_set` 占用，不能重名。
   - 依赖遵循 `//third_party/rust` 白名单。本卡的两段逻辑可以零外部依赖实现：base64 用常量表与 `u32` 打包单趟编解码，JSON 字符串转义按 RFC 8259 写死引号、反斜杠与控制字符分支。不要声明根 `Cargo.toml` 的 `[workspace.dependencies]`（当前不存在）；需要依赖时按仓库规范 `cargo add` 到具体 crate。

2. **命令行解析（`argv.rs`）**
   - 输入是 UTF-8 的 `argv` 切片、当前目录与可执行文件目录；输出是入口绝对路径、`test` 标志、入口之后的 `arg_li`，或一条明确的错误文本。路径存在性与绝对化用 `std::path`/`std::fs`，不引入 `GURL`。
   - 保留原语义：`--` 之后不再识别开关；`--name=value` 与 `--name value` 都接受；同一个开关以最后一次为准；被开关消费的位置参数从 `arg_li` 中移除；`.js`/`.mjs`（忽略 `?`/`#` 之后）才是启动脚本；无参数时依次找当前目录与可执行文件目录的 `main.js`。
   - 非法配置直接返回错误，不静默回退默认入口。

3. **宿主消息帧（`host_channel.rs`）**
   - `ScriptOfHostMessage` 预计算一次容量：JSON 转义后的 channel 长度 + base64 长度 `4 * ((bytes.len() + 2) / 3)` + 固定前缀；单次分配写完，不经过中间 `std::string`。
   - 按 `web0_site.h` 的 `web0_site_answer_t` 模式返回「指针 + 长度 + `web0_host_message_free`」，C++ 侧直接构造 `std::string` 或 `base::span`。
   - `DecodeHostMessage` 只接受标准 base64（含合法填充），非法输入返回 `false`，不做宽松修复；空 body 仍是空字节。
   - `CheckHostMessage` 的比较对象是 `kHostMessageByteMax`，错误文本与现有 `RangeError` 逐字一致。

4. **删除旧路径**
   - `host_channel.cc` 的帧编码/解码与校验整体删除，头文件只留 `kHostMessageByteMax`、`kHostMessageInFlightMax` 与 FFI 声明（或由 Rust 导出的符号直接替代）。
   - `config.cc` 只删命令行扫描与入口选择辅助函数；`LoadConfig` 仍负责 `Site::Open`、`Policy::Build` 与 `GURL` 组装。

## 三、测试

- `argv` 单测：`--test=x`、`--test x`、`--` 终止符、重复开关、开关值形如另一个开关、入口不是 `.js`、入口文件不存在、无参数时的默认 `main.js`、入口之后的参数保序。
- `host_channel` 单测：channel/消息长度 0、等于上限、上限 +1；channel 含引号、反斜杠、换行与 UTF-8；空 body、合法 base64、缺填充、非法字符、非 4 倍数长度。
- C++ 侧运行现有 `web0_client_test` 与 `web0_host_test`，确认启动参数与宿主消息行为逐字一致。

## 四、相对参考路径

- `embed/rust/cap/src/ffi.rs`（Text 与 `#![deny(unsafe_code)]` 的既有形状）
- `embed/include/web0_site.h`（返回缓冲区与 free 函数的既有形状）
- `embed/client/config.cc`
- `embed/client/config.h`
- `embed/plugin/host_channel.cc`
- `embed/plugin/host_channel.h`
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- `config.cc` 只减少命令行扫描与入口选择辅助函数，不承诺固定行数；`Config` 的 `GURL`/`Site`/`Policy`/`NativeWindowOptions` 结构不变。
- `host_channel.cc` 不再包含编码、解码与校验实现，只留常量与薄 FFI 胶水或 Rust 导出符号。
- `cargo test -p web0_core` 覆盖上述单测；`./script/build.js web0_client web0_host_test` 后运行对应 C++ 测试。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。

### 甄别记录（2026-12-13）

- **核实**：`embed/rust/core` 不存在；`embed/rust/{cap,policy,site}` 仍是三个独立 crate，全部零 `[dependencies]`，FFI 在各自 `ffi.rs`，crate 级 `#![deny(unsafe_code)]`。`embed/BUILD.gn` 的 `rust_static_library` 只列源码，外部 Rust 依赖只能走 `//third_party/rust/*`：`parking_lot v0_12`、`base64 v0_23`、`hashbrown` 可用，`ihash` 不在其中。GN 目标 `web0_core` 已被 C++ `source_set` 占用。
- **核实**：`crate/tool/cfg/src/manifest.rs` 解析的是打包清单 `app.toml`（`LinkMode`、macOS/Windows/Linux 字段），与 `config.cc` 的进程命令行/入口脚本无关。原卡“两套重复配置模型”“单一事实源”“净删 350+ 行”“<60 行薄包装”均不成立：`Config` 持有 `GURL`、`unique_ptr<Site>`、`NativeWindowOptions`，无法变成扁平 C 结构；`PolicyStore`/`ClientName` 还跨线程使用 `base::Lock` 与 `shared_ptr<const Policy>`。
- **核实**：`host_channel.cc` 确为 79 行，`CheckHostMessage`/`ScriptOfHostMessage`/`DecodeHostMessage` 三函数可整体迁走；base64 与 JSON 转义可零依赖实现，避免 GN 引入第二份 base64 版本。
- **分类 B**：迁移本身可行，但落在 C++/GN 侧，必须等 1801 建出 `embed/rust/core` 并重编 `web0_client`/`web0_host_test` 验收；本机 cargo 只能覆盖 Rust 单测，不属于 A。
- **修订**：删除 `crate/tool/cfg` 复用与“单一事实源”要求；config 范围收窄到命令行扫描与入口选择；删除固定净删行数与薄包装行数；行号引用改为符号名。
- **依赖**：1801 仍是 `todo`；本卡不使用 `ihash`；若后续确实需要 base64 crate，按 GN 白名单引 `//third_party/rust/base64/v0_23:lib`，不要编辑根 `Cargo.toml`。
