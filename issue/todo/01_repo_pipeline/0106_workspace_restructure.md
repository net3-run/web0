# 0106 工作区重组：删三层封装，特性表成唯一来源

目标包: 根工作区, script, tool, embed
目标文件: ./Cargo.toml, ./script/featureTable.js, ./script/gnGen.js, ./script/gnGen.test.js, ./script/build_key_vector.json, ./tool/featureMatrixCheck.js, ./tool/check.test.js, ./embed/BUILD.gn, ./crate/blink_plugin_sys/Cargo.toml, ./crate/blink_plugin/Cargo.toml, ./crate/blink_plugin_derive/Cargo.toml
前置依赖: 0105

## 一、闭环目标

方向变了：不再给 Tauri 提供运行时，也不做预构建二进制。工作区从“三层 Rust 封装”改成“插件 SDK”；特性的唯一来源从 `Cargo.toml` 移到 `script/featureTable.js`；`build_key` 去掉链接模式；嵌入层只留源码集与构建标志。

## 二、核心设计与规范要求

1. 删三个 crate：`blink-sys`、`blink-view`、`tauri-runtime-blink`，连同它们的文档、示例与测试。
2. 新建三个 crate 的骨架，只放清单、空库与文档：`blink-plugin-sys`、`blink-plugin`、`blink-plugin-derive`。内容从 0301 起填。根 `Cargo.toml` 的 workspace 成员随之更新。
3. 特性表是唯一来源。`FEATURE_LI` 去掉 `static` 与 `dynamic`；三个预设的定义从 `Cargo.toml` 搬进 `script/featureTable.js` 的 `PRESET_LI`；特性之间的蕴含关系（如 `webrtc` 依赖 `media-capture`）搬进 `IMPLY_LI`。`gnGen.js` 展开预设时用它们。
4. `build_key` 变成 `<chromium_ver>-<target_triple>-<sha256_12>`。参与散列的是激活特性去掉预设与 `macos-private-api`，去重排序后以逗号连接。Rust 那份实现随 `blink-sys` 删除，测试向量只留给 JS 用。
5. `gnGen.js` 去掉 `--link`、两个链接模式参数，以及随链接模式写的 `use_thin_lto`。客户端由 GN 做最终链接，ThinLTO 取上游 official 构建的默认值。iOS 的平台约束里只留 `jit`。
6. `tool/featureMatrixCheck.js` 去掉与 Cargo 特性表、三层依赖、预设成员有关的三组对账，改成三向一致：表的特性与预设、`issue/index.md` 的矩阵与预设表、`embed/*.gni` 的重新生成结果。`--build` 不再跑 cargo 矩阵。
7. `embed/BUILD.gn` 删掉 `blink_webview_static` 与 `blink_webview_shared`，保留 `blink_webview_core` 源码集、构建标志头与组。客户端目标由 0201 加。
8. `embed/blink_wv.gni` 与 `embed/blink_wv_flag.gni` 用 `--gni` 重新生成，两个链接模式参数随之消失。
9. 目录：`embed/core/` 还没有落地，直接按新布局建 `embed/client/`、`embed/plugin/`、`embed/include/`。
10. 文档：根 README 重写，三个旧 crate 的 README 删除，新 crate 各建 `i18n/zh/README.md` 与 `README.mdt`，按 `./skill/doc.md`。

## 三、测试

- `bun test script/ tool/ patch/` 全绿。快照重新录制后逐条过目：`args.gn` 里不再有链接模式与 `use_thin_lto`，`blink_wv.gni` 少两个参数。
- `cargo check --workspace` 通过。
- `tool/featureMatrixCheck.js` 输出 `feature: errors 0`。

## 四、相对参考路径

- `./script/featureTable.js`
- `./script/gnGen.js`
- `./tool/featureMatrixCheck.js`
- `./embed/BUILD.gn`

## 五、验收标准与执行命令

- `./test.sh` 全绿。
- `grep -ri "tauri\|prebuilt\|blink-sys\|blink-view" --include=*.md --include=*.js --include=*.gn --include=*.gni --include=*.toml .` 在 `issue/` 与 `skill/` 之外零命中。
