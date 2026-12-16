# 2501 `app://` 读路径的解析缓存

目标包: web0_core, embed/client
目标文件: ./embed/rust/core/src/site.rs, ./embed/rust/core/src/ffi.rs, ./embed/client/site.cc, ./embed/rust/core/tests/site.rs, ./embed/client/site_test.cc
前置依赖: 2009, 2301

## 一、闭环目标

`app://` 是客户端最热的 I/O 路径：一次页面加载几十个资源，每个请求今天都从零解析。`Site::target` 逐段拼 `PathBuf`，`Site::open` 对整条路径 `fs::canonicalize`（macOS 上逐分量 lstat），再 `File::open` 加 `metadata()`；开区间与后缀 `Range` 请求对同一文件付两遍。本卡给 `Site` 加一张按请求路径索引的解析缓存：命中时只付打开与校验两次系统调用，文件被替换或符号链接改指向时自然失效。

## 二、核心设计与规范要求

1. 缓存条目存规范化路径、`dev`、`ino`、MIME 与 charset，都是今天每次请求重新算的值。键是原始请求路径，值用 `Box<str>` 持有。容量封顶 4096，满了不再插入，不做 LRU：一次页面加载的资源数远小于封顶。
2. 命中校验：`File::open` 之后 `metadata()` 比对 `dev` 与 `ino`，这两次系统调用今天本来就要付。不符即丢掉条目，按未命中重走解析。符号链接改指向、文件被整体替换都落在 `dev` 或 `ino` 的变化上；原地改写不影响路径解析，大小与 `Range` 以打开后的 `metadata()` 为准。
3. 不缓存 `Missing`：删掉的文件下一次请求要重新看到它回来。目录跳转的目标照常解析一次，目标本身进缓存。
4. 并发：`Site` 已跨线程共享，缓存表用 `std::sync::Mutex`（GN 侧只能用 `./engine/src/third_party/rust/` 已有的 crate）。锁内只做查表与插入，规范化与打开都在锁外。两个线程同时未命中时各算一次、后写覆盖，结果相同。
5. `Target::File` 不再携带规范化 `PathBuf`：MIME 在解析时算一次存进条目，`Answer::File` 只带 MIME 与 charset。
6. `target()` 不再每次 `root.clone()`，在根路径的缓冲上追加一次。

## 三、测试

- `embed/rust/core/tests/site.rs`：同一文件连续读两次，第二次命中缓存（命中计数由测试接缝读出）；符号链接改指向后下一次读拿到新目标；文件被替换后大小与内容更新；删除后 404，再创建后又能读到；目录跳到 `index.html`；超过容量后表不再增长。
- `web0_client_test` 的 `site_test.cc` 回归，`Range`（两端、开区间、后缀、非法）与 `HEAD` 用例不变。

## 四、相对参考路径

- ./embed/rust/core/src/site.rs:114
- ./embed/rust/core/src/site.rs:169
- ./embed/rust/core/src/site.rs:202
- ./embed/client/site_loader.cc:141
- ./engine/src/third_party/rust/

## 五、验收标准与执行命令

- `cargo test -p web0_core`、`./test.sh`、`./sh/clippy.sh` 0 失败。
- 微基准写进实现记录：同一目录 50 个文件连续读，命中路径每请求的系统调用数为 2，改前是路径深度加 2。
- `Range` 请求的元数据与正文两段只解析一次。
