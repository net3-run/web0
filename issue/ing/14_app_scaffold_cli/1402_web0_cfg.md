# 1402 应用配置与目标模型（web0-cfg / serde_nt）

目标包: web0-cfg
目标文件: ./crate/web0_cfg/Cargo.toml, ./crate/web0_cfg/src/lib.rs, ./crate/web0_cfg/src/target.rs, ./crate/web0_cfg/src/manifest.rs, ./crate/web0_cfg/src/build_key.rs
前置依赖: 0106

## 一、闭环目标

交付脚手架与打包体系的纯模型基础 crate `web0-cfg`：使用 `serde_nt` 解析 NestedText 格式的应用清单 `web0.nt`，建模 5 端 × x86/arm 共 10 个目标与 `dylib`/`static`/`rebuild` 三模式、SVG 与产品图裁剪参数、原子裁剪特性表及与 `script/build_key_vector.json` 字节级一致的 `build_key` 算法，并能编译生成客户端运行期所需的精简 `client.json`。

## 二、核心设计与规范要求

1. 遵循 `./skill/rust.md` 全部规范：无英文复数命名（多值字段用 `_li` 后缀）、枚举用 `strum`、JSON 输出用 `sonic-rs`、禁止 `dyn`、错误用 `thiserror` 独立定义在 `error.rs`。
2. 5 端 × x86/arm 目标枚举 `Target`（10 个真实构建目标 + 别名解析）：
   - macOS：`aarch64-apple-darwin`（`mac-arm64`）、`x86_64-apple-darwin`（`mac-x64`）
   - Windows：`x86_64-pc-windows-msvc`（`win-x64`）、`aarch64-pc-windows-msvc`（`win-arm64`）
   - Linux：`x86_64-unknown-linux-gnu`（`linux-x64`）、`aarch64-unknown-linux-gnu`（`linux-arm64`）
   - Android：`aarch64-linux-android`（`android-arm64`）、`x86_64-linux-android`（`android-x64`）
   - iOS：`aarch64-apple-ios`（`ios-arm64`）、`aarch64-apple-ios-sim`（`ios-sim`；x86_64 模拟器按需可选映射）
   - 支持 `--target all`、平台组别名（如 `desktop`、`mobile`、`mac`、`win`、`linux`、`android`、`ios`）及 `host` 自动探测。
3. `serde_nt` 解析 `web0.nt`（NestedText 清单）：
   - 基本字段：`name`、`id`（反向域名包 ID）、`version`、`ui_dir`、`start`、`link_mode`（`dylib` | `static` | `rebuild`）；
   - 引擎与裁剪：`engine_preset`、`feature_li`、`engine_ver`、`mirror_url`；
   - 图标与产品图：`logo`（源 SVG 路径）、`icon_crop`（`[x, y, w, h]` 归一化裁切）、`icon_pad`、`icon_bg`、`icon_radius`、`splash`、`tray_icon`、`dmg_bg`、`win_banner`；
   - 插件与安全：`plugin_li`、`plugin_scheme`（默认 `web0`）、`origin_li`；
   - 5 端打包配置：macOS bundle/entitlements/签名标识、Windows exe 元数据/安装包信息、Linux desktop 分类、Android minSdk/targetSdk/keystore、iOS team/provisioning。
4. 运行期编译与校验：
   - 校验目标平台约束（例如 iOS 含 `jit` 时直接返回清晰错误码，复用与 `script/lib/featureTable.js` 一致的蕴含展开与 `build_key` 计算逻辑）；
   - 通过 `sonic-rs` 从 `web0.nt` 编译输出精简运行期 `client.json`（只包含客户端运行需要的字段）。

## 三、测试

- `cargo test -p web0-cfg`：对照 `./script/build_key_vector.json` 全部 7 组测试向量逐字校验 `build_key` 一致。
- 解析完整与最小两份 `web0.nt` 测试样例，断言默认值回填、非法目标/iOS JIT 报错、以及生成的 `client.json` 结构正确。

## 四、相对参考路径

- `./script/build_key_vector.json`
- `./script/lib/featureTable.js`
- `./skill/rust.md`

## 五、验收标准与执行命令

- `cargo test -p web0-cfg` 全绿，`./sh/clippy.sh` 零警告。
