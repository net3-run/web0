# 2403 BrowserClient UA 缓存与按需挂载、rebuild 并行入库与 GN 原生扫描加速

目标包: `embed/client`, `crate/tool/engine`, `tool`
目标文件: `embed/client/browser_client.cc`, `embed/client/file_dialog.cc`, `crate/tool/engine/src/rebuild.rs`, `tool/lib/featureCheck.js`
前置依赖: 2103

## 一、闭环目标

消除常规导航的重复字符串构造与无权限子资源工厂挂载，并加速源码重编入库与 40GB Chromium 源码树的 GN 参数核验：

1. `BrowserClient::GetUserAgent`/`GetUserAgentMetadata` 每次请求遍历 `ClientName()` 过滤 `Brand()`、查命令行、拼接插入字符串；`RegisterNonNetworkSubresourceURLLoaderFactories` 对任何来源都无条件 `factories->emplace(kPluginScheme, CreatePluginLoaderFactory())`，直到请求期才在 `PluginLoader` 拒绝。
2. `FileLiUnder` 对用户选择的目录做无上限 `base::FileEnumerator(recursive=true)`。
3. `rebuild::build` 对静态库/动态库、`icudtl.dat`、`web0.pak` 单线程 `copy`（256KB `BufReader`/`BufWriter`）并算 SHA-256。
4. `tool/lib/featureCheck.js` 的 `argReadSet` 用 `Bun.Glob` 枚举整个 `engine/src` 的 `BUILD.gn`/`*.gni`，逐批读入 JS UTF-16 字符串做正则。

## 二、核心设计与规范要求

1. **`browser_client.cc` UA 单次缓存与按需挂载**
   - `GetUserAgent`/`GetUserAgentMetadata` 用函数内 `static const base::NoDestructor<...>` 首次计算；配置在进程启动后不可变，后续直返常量，`Brand()`/`ClientVersion()` 不再每请求跑。
   - `RegisterNonNetworkSubresourceURLLoaderFactories` 只在 `request_initiator_origin` 满足 `Site::IsOrigin(*origin)`（受信任站点）时挂 `kPluginScheme` 工厂；外部网页不创建 Mojo 管道。worker 的 `RegisterNonNetworkWorkerMainResourceURLLoaderFactories` 同规则。
2. **`file_dialog.cc` 确定性上限**
   - `FileLiUnder` 增加 `kMaxFolderUploadFiles = 65536`，超过即停止枚举并返回空/错误，日志写明路径与上限；不无界增长。
3. **`rebuild.rs` 并行摘要与内核拷贝**
   - `art_li` 用 `std::thread::scope` 并行算 SHA-256；拷入 `stage` 用 `std::fs::copy`（macOS `clonefile`/`fcopyfile`、Linux `copy_file_range`/`FICLONE`），删除用户态 `BufReader`/`BufWriter` 双缓冲。
   - `engine_meta.nt` 与缓存落盘内容不变；`copy_digest` 只在 `pack`/`fetch` 的流式路径保留。
4. **`featureCheck.js` 原生 `rg`**
   - `argReadSet` 直接 `rg --no-config -uuu -I -w -o -g 'BUILD.gn' -g '*.gni' -e <pattern> <src_dir>`（`Bun.spawn`），把命中参数名去重写入 `Set`；JS 堆不驻留大文本。`rg` 不存在时直接报错，不回退 `Bun.Glob`。

## 三、测试

- `browser_client`/`security`：UA 与 `UserAgentMetadata` 品牌列表与原输出一致；不受信任网页不能解析 `web0:`，受信任页面与获授 `plugin:*` 的来源正常导入。
- `crate/tool/engine`：`rebuild::build` 产物摘要、`engine_meta.nt`、缓存落盘一致。
- `tool/check.test.js`：`argReadSet` 在样本 GN 目录与边界词匹配下结果与原逻辑一致。

## 四、相对参考路径

- `embed/client/browser_client.cc`
- `embed/client/file_dialog.cc`
- `crate/tool/engine/src/rebuild.rs`
- `tool/lib/featureCheck.js`
- `tool/check.test.js`

## 五、验收标准与执行命令

- `GetUserAgent`/`GetUserAgentMetadata` 只构造一次；非站点来源不分配 `PluginLoaderFactory`。
- `FileLiUnder` 超过 `kMaxFolderUploadFiles` 即停；`rebuild.rs` 并行摘要 + `std::fs::copy`；`argReadSet` 走 `rg`。
- 执行 `./test.sh`、`cargo test -p web0_engine`、`bun test tool/check.test.js` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`cargo test -p web0_engine` + `bun test tool/check.test.js` 可验）。

- 前提核对：`BrowserClient::GetUserAgent` 仍每次 `embedder_support::GetUserAgent()` + `Brand()` + `ClientVersion()`；`RegisterNonNetworkSubresourceURLLoaderFactories` 在 `if (HasSite() && Site::IsOrigin(...))` 之外仍无条件 `factories->emplace(kPluginScheme, CreatePluginLoaderFactory())`。`FileLiUnder` 仍 `base::FileEnumerator(dir, true, FILES)` 无上限。`rebuild.rs` 的 `copy` 仍 `BufReader::with_capacity` + `BufWriter::with_capacity` + `cache::copy_digest`，`build` 的 `for (name, from) in &art_li` 串行。`featureCheck.js` 的 `argReadSet` 仍 `new Bun.Glob(FILE_GLOB)` + 逐文件读。
- 已修：行号（`browser_client.cc:59-83/131-148`、`file_dialog.cc:30-38/64-73`、`rebuild.rs:110-115/192-206`、`featureCheck.js:203-224`）改为 `GetUserAgent`/`GetUserAgentMetadata`/`RegisterNonNetworkSubresourceURLLoaderFactories`/`FileLiUnder`/`rebuild::build`/`argReadSet` 符号；把“`--no-tests`/回退 Bun.Glob”删除，`rg` 缺失直接报错。
- 排序：2103（`cache::Meta::scan` 与 `copy_digest` 的多核/流式化）→ 本卡；2103 改 `cache.rs`/`pack.rs`/`fetch.rs`，本卡改 `rebuild.rs`，不冲突。
- 与 P18/P19 重叠：1805/1807 不碰 `browser_client.cc`/`file_dialog.cc`/`rebuild.rs`/`featureCheck.js`；无同文件冲突。
- 结论：保留，A 类。
