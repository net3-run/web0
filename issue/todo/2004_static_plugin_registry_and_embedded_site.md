# 2004 static 模式静态插件注册表与单文件只读资产归档内嵌

目标包: `embed/rust/core`, `embed/plugin`, `embed/client`, `crate/tool/pack`, `embed/BUILD.gn`
目标文件: `embed/rust/core/src/plugin_registry.rs`, `embed/rust/core/src/site.rs`, `embed/plugin/plugin_host.cc`, `embed/client/site_loader.cc`, `crate/tool/pack/src/lib.rs`, `embed/BUILD.gn`
前置依赖: 1405, 1801, 1904

## 一、闭环目标

总纲第五节定义了 `dylib`、`static` 与 `rebuild` 三种应用构建形态，但当前 `loadPlugin(name)` 仅面向磁盘动态库加载，`app://localhost/` 资产也依赖磁盘目录。本卡打通 `static` 单文件分发闭环：同一份 `main.js` 无需修改即可在 `dylib`、`static` 与 iOS framework 下无缝运行，且生产单文件二进制可直接内嵌只读压缩资产归档。

## 二、核心设计与规范要求

1. **统一的静态插件注册表（零 `main.js` 改动）**
   - 在 `embed/rust/core/src/plugin_registry.rs` 定义静态插件表符号约定（如 `web0_static_plugins_count` / `web0_static_plugins_ptr`，由 `web0_pack` 在 `static` 链接壳中自动生成，无 `inventory`/链接器魔法段跨平台兼容隐患）。
   - `loadPlugin(name)` 查找顺序固定为：**先查编译期静态注册表（$O(1)$）→ 命中则直接调用其 `web0_plugin_main` → 未命中再按 `dylib` 路径动态加载**；在 `static` 纯单文件模式下若未命中直接报错，不做多余磁盘探测。
2. **只读单文件资产归档内嵌（`EmbeddedSite`）**
   - `web0_pack` 在 `static` 打包时将 `main.js` 与 `ui/` 目录打包为紧凑只读归档（索引表按路径哈希排序 + 可选 zstd 压缩，内存对齐可直接切片读取）并链接进可执行文件数据段。
   - `embed/rust/core/src/site.rs` 启动时检测是否存在内嵌归档：存在则 `app://localhost/` 与 `main.js` 全部走内存零 syscall 查表读取（$O(1)$ 哈希查找），不存在则走常规本地目录读取，消除生产包携带大量零散前端文件的部署痛点。

## 三、测试

- 单元测试覆盖静态插件表命中、缺失报错、与 `EmbeddedSite` 归档索引查表、目录默认 `index.html` 与 MIME 识别。
- 端到端测试用 `web0 pack --mode static` 将示例应用打成单文件可执行程序，挪到空临时目录运行并验证插件与页面资源全部正常加载。

## 四、相对参考路径

- `embed/plugin/plugin_host.cc`
- `embed/client/site_loader.cc`
- `embed/rust/site/src/lib.rs`
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- 同一份 `main.js` 在 `dylib` 与 `static` 模式下零代码改动运行。
- `static` 产物移至无 `ui/` 目录的空路径仍可完整启动并加载全部页面与插件。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
