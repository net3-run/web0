# 2103 引擎打包与拉取单趟流式校验与多核 Zstd/SHA-256 加速

目标包: `crate/tool/engine`
目标文件: `crate/tool/engine/src/pack.rs`, `crate/tool/engine/src/fetch.rs`, `crate/tool/engine/src/cache.rs`
前置依赖: 无

## 一、闭环目标

消除 `web0_engine` 面对 GB 级归档的多趟全盘读写与单线程压缩/哈希：

1. `pack()` 依次 `engine.check()`、单线程 `write_archive`、`cache::digest_file(&archive)` 重读整包算 SHA-256、`expand(&archive, &check)` 再解压到临时目录并 `Engine::open_at(...).check_at()` 逐文件重读哈希；磁盘 I/O 放大 3–4 倍。
2. `fetch::pull()` 先把 `.tar.zst` 落盘，再 `pack::expand` 解压到 `tree/`，然后 `engine.check_at()` 重读全部解压文件。
3. `Meta::scan` 对 `file_li` 逐个 `digest_file` 串行算 SHA-256。

## 二、核心设计与规范要求

1. **`pack.rs` 单趟写盘算哈希 + 多核 Zstd + 内存流式验包**
   - `write_archive` 的 `zstd::Encoder` 开 `multithread(threads)`（`std::thread::available_parallelism()`，至少 1）。
   - 封装 `HashWriter<W: Write>`，写盘同时更新 `Sha256`，`write_archive` 直接返回归档摘要；删除 `pack()` 里的 `cache::digest_file(&archive)`。
   - 自检改流式：`File::open(&archive)` → `zstd::Decoder` → `tar::Archive::entries()` 逐条目在内存算 SHA-256 并对 `engine_meta.nt`；不再建 `check/` 临时目录，也不再 `Engine::open_at` 二次读盘。
2. **`fetch.rs` 边下边解边校验**
   - 用 `HashReader<R: Read>` 包住 HTTP 响应流：一次完成“下载 → 校验 `package.sha256` → `zstd::Decoder` → `tar::Archive` 解包到 `tree/`”，写每个条目时用 `cache::copy_digest` 记录文件 SHA-256；流结束核验归档摘要与清单。删除 stage 里的中间 `.tar.zst` 与二次 `engine.check_at()`。
3. **`cache.rs` 多核摘要**
   - `Meta::scan`（`is_hash == true`）用 `std::thread::scope` 并行 `digest_file` 各文件；`lib_name`/`HEADER`/`PAK`/`ICU` 的存在性检查保持单趟。
4. **路径安全不放松**
   - 流式解包拒绝绝对路径、`..` 与符号链接条目；篡改归档或单文件摘要都 fail-closed，临时目录在错误路径清理。

## 三、测试

- `crate/tool/engine/tests/pack.rs`、`tests/fetch.rs` 全量通过；补篡改归档、篡改单文件摘要、路径穿越/符号链接三个负例，验证无残留临时文件。
- 基准对比 500MB+ 目录的 `pack()`/`pull()` 耗时与磁盘总写入字节数。

## 四、相对参考路径

- `crate/tool/engine/src/pack.rs`
- `crate/tool/engine/src/fetch.rs`
- `crate/tool/engine/src/cache.rs`
- `crate/tool/engine/tests/pack.rs`
- `crate/tool/engine/tests/fetch.rs`

## 五、验收标准与执行命令

- `pack()` 不调用 `cache::digest_file(&archive)`，不建 `check/` 目录，不再 `Engine::open_at(check)`。
- `pull()` 不落盘中间 `.tar.zst`，解包后不重读全部文件做二次哈希。
- 执行 `cargo test -p web0_engine`、`./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`cargo test -p web0_engine` 可验；大数据集基准用本机磁盘）。

- 前提核对：`pack()` 仍 `engine.check()` → `write_archive` → `cache::digest_file(&archive)` → `expand(&archive, &check)` → `Engine::open_at(&check).check_at(Step::Pack)`；`fetch::pull` 仍 `download(..., &archive)` → `pack::expand(&archive, &tree)` → `engine.verify_at` → `engine.check_at`；`Meta::scan` 的 `is_hash` 分支仍是 `for file in &self.file_li { digest_file(...) }`。1404 刚实现该 crate，行号比卡里旧值后移。
- 已修：原卡的行号引用改为 `pack`/`write_archive`/`pull`/`download`/`Meta::scan` 符号；补路径安全不放松一条，避免流式解包引入路径穿越。
- 依赖：无未归档依赖；1404 已归档，本卡是其性能收尾。
- 与 P24 重叠：2403 改 `rebuild.rs` 的产物入库，不改 `pack.rs`/`fetch.rs`/`cache.rs` 的 `digest_file`/`copy_digest`；本卡先做，2403 可复用 `std::thread::scope` 风格。
- 结论：保留，A 类。
