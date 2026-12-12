# 2103 引擎打包与拉取单趟流式校验与多核 Zstd/SHA-256 加速

目标包: `crate/tool/engine`
目标文件: `crate/tool/engine/src/pack.rs`, `crate/tool/engine/src/fetch.rs`, `crate/tool/engine/src/cache.rs`
前置依赖: 1801

## 一、闭环目标

消除 `web0-engine` 面对 GB 级引擎归档时的多次整盘重复读写与单线程压缩/哈希瓶颈：

1. **`pack()` 三趟全盘读写 + 单线程 Zstd**（`pack.rs:38-97`）：打包一个 GB 级引擎时依次执行：① 单线程哈希所有源文件（`engine.check()`）；② 单线程 `zstd::Encoder` 写盘生成 `.tar.zst`；③ 重新从磁盘完整读取 `.tar.zst` 计算 SHA-256（`cache::digest_file(&archive)`）；④ 将整个 `.tar.zst` 再次完整解压回临时目录 `check/`（`expand(&archive, &check)`）并逐文件重新读盘算 SHA-256。总磁盘 I/O 放大 3–4 倍。
2. **`fetch::pull()` 两趟写盘 + 三趟读盘**（`fetch.rs:74-88`）：先将下载的 `.tar.zst` 完整落盘，再重读该归档解压到 `tree/`，随后再重读 `tree/` 下所有解压文件做 `engine.check_at()`。
3. **`Meta::scan` 串行哈希**（`cache.rs:171-190`）：对 `file_li` 中多个大文件（动态库/静态库、`icudtl.dat`、`web0.pak` 等）在单线程顺序计算 SHA-256。

## 二、核心设计与规范要求

1. **`pack.rs` 单趟写盘算哈希 + 多核 Zstd + 内存流式验包**
   - `write_archive` 启用 `encoder.multithread(threads)`（取 `std::thread::available_parallelism()`，至少为 1），显著加速 GB 级归档压缩。
   - 封装轻量 `HashWriter<W: Write>`，在 `write_archive` 写盘的同时同步更新 `Sha256`，直接返回归档摘要，彻底删除写完后再次 `cache::digest_file(&archive)` 的整盘重读。
   - 归档自检改为流式内存校验：`File::open(&archive)` → `zstd::Decoder` → `tar::Archive::entries()` 逐条目在内存中流式计算 SHA-256 并与 `engine_meta.nt` 比对，零临时解压落盘、零 `check/` 目录清理。
2. **`fetch.rs` 流式边下边解边校验**
   - 封装 `HashReader<R: Read>` 包裹 HTTP 响应流：单趟完成 **HTTP 下载 → 校验归档 `package.sha256` → `zstd::Decoder` → `tar::Archive` 解包到 `tree/`**，写每个条目时同步通过 `copy_digest` 记录每文件 SHA-256；流结束后一次核验归档摘要与 `engine_meta.nt` 清单，彻底消除临时 GB 级 `.tar.zst` 落盘与二次重读。
3. **`cache.rs` 多核并行摘要校验**
   - `Meta::scan`（`is_hash == true`）使用标准库 `std::thread::scope`（零新增依赖）并行计算 `file_li` 各文件 SHA-256。

## 三、测试

- `crate/tool/engine/tests/pack.rs` 与 `tests/fetch.rs` 全量通过；补充篡改归档字节、篡改单文件摘要、非法路径条目（路径穿越/符号链接）三个负例测试，验证流式路径 fail-closed 且无残留临时文件。
- 基准对比 500MB+ 目录的 `pack()` / `pull()` 耗时与磁盘总写入字节数。

## 四、相对参考路径

- `crate/tool/engine/src/pack.rs`
- `crate/tool/engine/src/fetch.rs`
- `crate/tool/engine/src/cache.rs`

## 五、验收标准与执行命令

- `pack()` 不再调用 `cache::digest_file(&archive)`，也不再将归档解压到临时目录 `check/`。
- `pull()` 不再落盘中间 `.tar.zst` 文件，也不再在解包后重读全部文件做二次哈希。
- 执行 `cargo test -p web0_engine` 与 `./sh/clippy.sh` 全部通过。
