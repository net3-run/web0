# 2004 static 模式静态插件表与单文件只读资产归档内嵌

目标包: `embed/rust/core`, `embed/plugin`, `embed/client`, `crate/tool/pack`, `embed/BUILD.gn`
目标文件: `crate/tool/pack/src/static_shell.rs`, `embed/rust/core/src/site.rs`（1801 后）, `embed/plugin/plugin_host.cc`, `embed/client/site_loader.cc`, `embed/include/web0_site.h`, `embed/BUILD.gn`
前置依赖: 1405, 1801, 2009

## 一、闭环目标

总纲第五节定义了 `dylib`、`static` 与 `rebuild` 三种构建形态。1405 已把 `static` 壳设计成“`Cargo.toml` 依赖各插件 crate、打开 `static-plugin`、把 `web0_plugin_static_<名>` 函数指针放进 `web0_engine_cfg_t::static_plugin_li`、链接 `web0_engine_static`”，但该契约尚未实现；`PluginHost::Load` 仍只走 `base::LoadNativeLibrary` + `dlsym("web0_plugin_main")`，`app://localhost/` 也仍只读磁盘目录。本卡补齐 `static` 的静态插件表与单文件只读资产归档，让同一份 `main.js` 在 `dylib`、`static` 与 iOS framework 下不改代码即可运行。

## 二、核心设计与规范要求

1. **静态插件表沿用 1405 的契约，不再另造符号**
   - 以 `web0_engine_cfg_t::static_plugin_li`（`web0_pack` 在 `static` 壳里生成）为唯一入口：每项是插件名与 `web0_plugin_main` 指针。`PluginHost::Load` 先查该表，命中直接调用 `web0_plugin_main` 完成握手；未命中再按 `dylib` 路径 `base::LoadNativeLibrary`。
   - `static` 单文件模式（`web0_engine_cfg_t::mode == static`）下未命中即报错，不做磁盘探测；`dylib`/`rebuild` 模式保持现有路径解析。`embed/rust/core/src/plugin_registry.rs` 只持有这张只读切片的索引，不引入 `inventory` 或链接器 magic section。
2. **只读单文件资产归档（`EmbeddedSite`）**
   - `crate/tool/pack/src/static_shell.rs` 在 `static` 打包时把 `main.js` 与 `ui/` 打成只读归档（路径哈希排序的索引表 + 可选 zstd），链接进可执行文件数据段；`web0_pack` 同时生成 `main.js` 的归档内路径。
   - `embed/rust/site` 的 `Site` 增加一个 `Backend`：目录后端沿用现有 `target`/`file`，归档后端按索引 O(1) 查表、直接从只读映射切片返回，零 syscall。`web0_site_read` 的 C 接口只增一个 `(offset, len)` 区间参数（与 2009 共用），不新增并行的第二套读取函数。
   - 归档不存在时（`dylib` 模式）走目录后端；这是构建形态差异，不是运行时回退分支：形态在 `web0_engine_cfg_t` 里确定。
3. **资源与插件同源**
   - 静态插件名与 `plugin_li` 的校验复用 `PluginHost` 现有的注册表与 `Find`（原 1904 的注册表迁 Rust 已撤销，注册表留在 C++）；归档内 `ui/` 缺失、路径穿越或索引校验失败直接让启动失败，不静默落到空页面。

## 三、测试

- `crate/tool/pack/tests`：`static` 壳生成的 `static_plugin_li` 命中、缺失报错；归档索引查表、`index.html` 默认项、MIME 识别。
- `embed/rust/site/tests`：归档后端与目录后端对同一组路径返回相同 `mime`/`charset`/字节；越界与符号链接拒绝。
- 端到端：`web0 pack --mode static` 把示例应用打成单文件，挪到空临时目录运行，插件与页面全部加载。

## 四、相对参考路径

- `issue/todo/1405_web0_pack.md`
- `crate/tool/engine/src/lib.rs`
- `embed/plugin/plugin_host.cc`
- `embed/client/site_loader.cc`
- `embed/rust/site/src/lib.rs`
- `embed/rust/site/src/ffi.rs`
- `embed/include/web0_site.h`
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- `static` 模式只认 `web0_engine_cfg_t::static_plugin_li`，无 `inventory`、无第二套静态符号；同一份 `main.js` 在 `dylib` 与 `static` 下零改动运行。
- `static` 产物移到无 `ui/` 目录的空路径仍能完整启动；归档路径穿越与索引损坏直接失败。
- 执行 `cargo test -p web0_pack -p web0_site`、`./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 B（方向成立，但前置 1405 未归档，且静态插件契约必须服从 1405，目标文件与符号需改写）。

- 前提核对：`crate/tool/pack` 目录不存在，1405 仍是 `todo`；1405 已设计 `web0_engine_cfg_t::static_plugin_li` + `web0_plugin_static_<名>` + `web0_engine_static`，但代码里没有 `web0_engine_cfg_t`。`embed/plugin/plugin_host.cc` 的 `PluginHost::Load` 只有 `base::LoadNativeLibrary`/`GetFunctionPointerFromNativeLibrary("web0_plugin_main")`。
- 前提核对：1801 已把 `embed/rust/{cap,policy,site}` 合并为 `embed/rust/core`；`embed/rust/core/src/site.rs` 的 `Site::read` 仍用 `fs::read` 整文件读，`web0_site_read` 只有 `path` 参数，无区间；无归档后端。
- 已修：删掉自造的 `web0_static_plugins_count`/`web0_static_plugins_ptr`，改为 1405 的 `static_plugin_li`；目标文件从 `crate/tool/pack/src/lib.rs` 改到 `static_shell.rs`；site 路径已是 `embed/rust/core/src/site.rs`；增加 `embed/include/web0_site.h` 与 `ffi.rs`。
- 排序：1801（site 合并）→ 1405（static 壳）→ 2009（区间读取）→ 本卡。若本卡先做，`web0_site_read` 的区间签名会被 2009 再改一次。
- 与 P18/P19 重叠：1801 合并 site crate 已改本卡的目标；原 1904 的 `plugin_host.cc` 注册表迁 Rust 已撤销，注册表留在 C++，本卡只加静态表查询；1805 已把 `plugin_host` 的 `std::map` 扁平化。
- 结论：保留但改写，B 类；在 1405 归档前不认领。
- **本机阻塞点（2026-12-13）**：1405 未归档——`crate/tool/pack` 目录不存在，`web0_engine_cfg_t::static_plugin_li` 与 `web0_engine_static` 尚未实现；`static` 壳的符号契约只能等 1405 定稿后落地，本卡不能自造第二套静态插件表。
