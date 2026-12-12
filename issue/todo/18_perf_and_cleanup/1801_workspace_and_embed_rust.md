# 1801 工作区依赖统一、嵌入 Rust crate 合并与 policy/site 复杂度优化

目标包: `Cargo.toml`, `embed/rust/core`, `embed/BUILD.gn`, `crate/builtin/tray`
目标文件: `Cargo.toml`, `embed/rust/core/Cargo.toml`, `embed/rust/core/src/lib.rs`, `embed/rust/core/src/cap.rs`, `embed/rust/core/src/policy.rs`, `embed/rust/core/src/origin.rs`, `embed/rust/core/src/site.rs`, `embed/rust/core/src/mime.rs`, `embed/BUILD.gn`, `crate/builtin/tray/tests/host/mod.rs`
前置依赖: 1709

## 一、闭环目标

梳理 Rust 工作区依赖拓扑与嵌入层 Rust crate 边界，消除重复版本声明、微型 crate 胶水膨胀、高复杂度线性扫描、防御式回退及 1709 遗漏的 1578 行复制测试宿主：

1. 对标 `deno_core/Cargo.toml` 与 `napi-rs/Cargo.toml`，在根 `Cargo.toml` 建立 `[workspace.dependencies]` 与 `[workspace.lints]`，消除 `serde`（`1.0.229` vs `1.0.230`）版本漂移及 `thiserror`/`sha2`/`sonic-rs`/`serde_nt`/`parking_lot`/`image` 在 13 个 crate 中的重复声明。
2. 将 `embed/rust/cap`（322 行）、`embed/rust/policy`（853 行）、`embed/rust/site`（578 行）三个微型 crate 合并为单一 `embed/rust/core`（对外单一 `rust_static_library` GN 目标），删掉 3 套重复的 `Cargo.toml`、`error.rs`、`ffi.rs` 和 C 头文件胶水。
3. 修复并优化 `policy` 与 `site` 的时间/空间复杂度和 bug：`Policy::allows` 从 $O(R \times A)$ 线性扫描改为 `u64` 位掩码 $O(1)$ 位运算；修复 `Host::Under` 大小写敏感 bug；压缩 `site` 每次读文件的 4–6 次系统调用；删除 `mime.rs` 的防御式 UTF-8 校验。
4. 将 `crate/builtin/tray/tests/host/mod.rs`（1578 行完整复制的 mock host）迁移到 1709 抽出的 `plugin_test_host`，彻底删除重复代码。

## 二、核心设计与规范要求

1. **工作区依赖与 lint 统一**
   - 根 `Cargo.toml` 增加 `[workspace.dependencies]`，钉死 `serde`、`thiserror`、`sha2`、`sonic-rs`、`serde_nt`、`parking_lot`、`image`、`syn`、`quote`、`proc-macro2` 等共享依赖；所有成员 `Cargo.toml` 改为 `xxx.workspace = true`。
   - 根 `Cargo.toml` 增加 `[workspace.lints.rust]` 与 `[workspace.lints.clippy]`，所有成员启用 `[lints] workspace = true`，消除各 crate 各自为政的 lint 漂移。
2. **合并 `embed/rust/{cap,policy,site}` 为 `embed/rust/core`**
   - 合并后目录为 `embed/rust/core`，内部按模块 `cap`、`policy`、`origin`、`site`、`mime`、`ffi` 组织，复用单一错误类型与 C FFI 字符串/切片桥接工具。
   - `embed/BUILD.gn` 中三个 `rust_static_library("policy")` / `rust_static_library("cap")` / `rust_static_library("site")` 收口为单一 `rust_static_library("embed_core")`，删除旧目录与多余头文件，不保留旧目标兼容别名。
3. **`policy` 算法从 $O(R \times A)$ 降为 $O(1)$ 位掩码并修复大小写 bug**
   - `PERM_LI` 共 40 项能力，直接用 `u64` 位掩码表示规则的允许集合；`Rule` 不再持有 `Vec<Allow>` 堆分配。`Policy::allows(origin, perm)` 对命中的规则仅做 `(rule.mask & bit) != 0`，时间复杂度降为 $O(1)$（按规则数线性匹配 origin，单规则内 $O(1)$），空间上每条规则从堆 `Vec` 降为 8 字节标量。
   - `embed/rust/policy/src/origin.rs:58`：`Host::Under` 当前使用大小写敏感的 `strip_suffix`，与大小写不敏感的 `Host::Only` 不一致且存在绕过/误拒风险；改为解析期统一 ASCII 小写归一化，运行时零分配直接比对，删除运行时重复大小写转换。
4. **`site` 减少冗余系统调用与 `mime` 去防御式编程**
   - `embed/rust/site/src/lib.rs:110-125`：当前单次读取最多触发 4–6 次 syscall（`canonicalize` + `metadata` + `canonicalize(index)` + `metadata(index)` + `fs::read`）；改为在根路径校验后直接 `File::open` + `metadata()`（`fstat`）一步完成存在性、类型与大小判断，目录则直接打开 `index.html`，消除 TOCTOU 与多余 `stat`/`canonicalize`。
   - `embed/rust/site/src/mime.rs:62-72`：删掉对 ASCII 小写字节再调用 `str::from_utf8` 的防御分支，直接按 `&[u8]` 匹配扩展名表。
5. **删除 `tray` 复制的 1578 行测试宿主**
   - `crate/builtin/tray/tests/host/mod.rs` 改为直接依赖 `plugin_test_host`，只保留 tray 专属的最小事件断言，整文件删除多余的 1500+ 行重复 mock 实现。

## 三、测试

- 单元测试覆盖 `Policy::allows` 位掩码边界（第 0 位、第 39 位、组合权限、空权限）与 `Host::Under` 混合大小写域名匹配（如 `Sub.Example.COM` 匹配 `*.example.com`）。
- 单元测试覆盖 `site` 读取常规文件、目录回落 `index.html`、符号链接逃逸拒绝及常见 MIME 扩展名（含大写扩展名 `.HTML`/`.WASM`）。
- 运行 `crate/builtin/tray` 全量集成测试，确认迁移到 `plugin_test_host` 后行为完全一致。

## 四、相对参考路径

- `Cargo.toml`
- `embed/BUILD.gn`
- `embed/rust/cap/src/lib.rs`
- `embed/rust/policy/src/lib.rs`
- `embed/rust/policy/src/origin.rs`
- `embed/rust/site/src/lib.rs`
- `embed/rust/site/src/mime.rs`
- `crate/builtin/tray/tests/host/mod.rs`

## 五、验收标准与执行命令

- `Cargo.toml` 完成 `[workspace.dependencies]` 与 `[workspace.lints]` 统一，无重复第三方版本漂移。
- `embed/rust/{cap,policy,site}` 已合并删除，仅剩 `embed/rust/core`，`embed/BUILD.gn` 仅保留单一 `rust_static_library`。
- `crate/builtin/tray/tests/host/mod.rs` 删减 1400+ 行重复代码。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿，零新增 warning。
