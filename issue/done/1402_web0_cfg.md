# 1402 应用配置与目标模型（web0_cfg / serde_nt）

目标包: web0_cfg
目标文件: ./crate/tool/cfg/Cargo.toml, ./crate/tool/cfg/src/lib.rs, ./crate/tool/cfg/src/error.rs, ./crate/tool/cfg/src/target.rs, ./crate/tool/cfg/src/manifest.rs, ./crate/tool/cfg/src/build_key.rs, ./crate/tool/cfg/src/table.rs, ./crate/tool/cfg/tests/vector.rs, ./crate/tool/cfg/tests/manifest.rs, ./script/lib/gnArg.js
前置依赖: 0106

## 一、闭环目标

交付脚手架与打包体系的纯模型基础 crate `web0_cfg`：使用 `serde_nt` 解析 NestedText 格式的应用清单 `web0.nt`，建模 5 端 × x86/arm 共 10 个目标与 `dylib`/`static`/`rebuild` 三模式、SVG 与产品图裁剪参数、原子裁剪特性表及与 `script/build_key_vector.json` 字节级一致的 `build_key` 算法，并能编译生成客户端运行期所需的精简 `client.json`。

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
5. 特性表在 Rust 侧是一张生成的文件 `./crate/tool/cfg/src/table.rs`：`bun script/gnGen.js --gen` 与两个 gni 一起写出，名字按下标占一位，`NAME_LI`、`IDX`（`phf` 完美散列）、蕴含关系的扁平数组 `DEP_LI` 与偏移 `OFF_LI`、不参与构建键的 `SKIP`、iOS 拒绝的 `IOS_BAN`。生成器原来的 `--gni` 改名 `--gen`，`tool/lib/featureCheck.js` 的陈旧检查跟着覆盖三个文件。表超过 128 个名字生成器直接报错，掩码是 `u128`。
6. `build_key` 只散列清单里写出来的名字，预设不展开：`preset-standard` 与 `jit` 的键等于只有 `jit` 的键，测试向量就是这么钉的（第 3 组）。iOS 的拒绝要展开之后再看，否则 `jit-baseline` 蕴含的 JIT 漏判。`close` 仍是完整的展开，供 1404 生成 `args.gn` 与 `--features` 解析使用。
7. 目标的选择单独一个类型 `TargetSet`（十个目标一位），`resolve` 认 `all`、`host`、`desktop`、`mobile`、五个系统名、别名与三元组；`host` 按 `std::env::consts` 推，iOS 模拟器与真机在同一个 `target_os` 下不可区分，按 `target_env = "sim"` 判断，未在真机验证。
8. `Manifest` 用 `deny_unknown_fields`，逐字段 `#[serde(default = ...)]`，没写的回填默认值，拼错的字段直接报错；五个平台小节整体 `#[serde(default)]`，委托各自的 `Default`。`name`、`id`、`version` 必须写。校验 `check` 与 `client_json` 分开，前者给打包流程，后者给运行期，`Client` 全借用清单。
9. 测试在 `./crate/tool/cfg/tests/`：`vector.rs` 用 `include_str!` 在编译期读仓库根的向量文件，`manifest.rs` 用最小与完整两份清单覆盖默认值、字段回读、裁剪框越界、iOS JIT、`client.json` 的字段取舍。
10. NestedText 的叶子是字面文本，值两侧的引号属于值本身（`icon_bg: "1a73e8"` 读到的是带引号的串），文档示例都写不带引号的形式。

## 三、测试

- `cargo test -p web0_cfg`：对照 `./script/build_key_vector.json` 全部 7 组测试向量逐字校验 `build_key` 一致。
- 解析完整与最小两份 `web0.nt` 测试样例，断言默认值回填、非法目标/iOS JIT 报错、以及生成的 `client.json` 结构正确。

## 四、相对参考路径

- `./script/build_key_vector.json`
- `./script/lib/featureTable.js`
- `./skill/rust.md`

## 五、验收标准与执行命令

- `cargo test -p web0_cfg` 全绿（9 例），`cargo clippy -p web0_cfg --all-targets -- -D warnings -W clippy::absolute_paths` 零警告。
