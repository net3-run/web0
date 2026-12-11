# 1408 清单不再生成应用配置

目标包: web0_cfg
目标文件: ./crate/tool/cfg/src/manifest.rs, ./crate/tool/cfg/src/error.rs, ./crate/tool/cfg/Cargo.toml, ./crate/tool/cfg/tests/manifest.rs, ./crate/tool/cfg/README.mdt, ./crate/tool/cfg/i18n/zh/README.md
前置依赖: 0208

## 一、闭环目标

`web0.nt` 只描述打包：应用的身份、目标、图标、要带上的页面目录与插件库。它不再生成 `client.json`，客户端也不读它生成的任何运行期配置。入口与行为由应用自己的启动脚本决定。

## 二、核心设计与规范要求

1. 删除 `Client`、`Manifest::client()`、`check_client()`、`client_json()` 与 `Error::Client`；`sonic-rs` 依赖随之删除。
2. 删除 `Manifest.window` 与 `Window` 结构：初始窗口的尺寸与形态由启动脚本 `import { open } from 'web0:window'` 后调 `open` 决定，页面入口用内置缺省值与命令行开关。
3. 保留 `ui_dir`、`start` 与 `plugin_li`：前两个说打包时把哪个目录放到站点根、入口文件叫什么；`plugin_li` 说打哪些插件库进包。`start` 的缺省从 `index.html` 改为 `main.js`。
4. 测试删掉 `client.json` 的两条与窗口缺省的断言，保留目标、特性、图标、裁剪与未知键的用例。
5. 1401、1405、1407 三张卡里的 `client.json` 与“精简配置”改成“启动脚本与插件库”：打包把 `ui/` 放进站点根，把 `start` 指向的 JS 当命令行入口，插件库放进平台约定的目录。

## 三、测试

- `cargo test -p web0_cfg`：清单的字段、缺省值、未知键、目标与特性的校验、图标的裁剪与留白。
- `cargo test -p web0_cfg` 不再有 `client_json` 的用例；`start` 缺省是 `main.js`。
- 文档里不再出现 `client.json`。

## 四、相对参考路径

- `./crate/tool/cfg/src/manifest.rs`
- `./crate/tool/cfg/tests/manifest.rs`
- `./issue/todo/14_app_scaffold_cli/1401_engine_lib_entry.md`
- `./issue/todo/14_app_scaffold_cli/1405_web0_pack.md`
- `./issue/todo/14_app_scaffold_cli/1407_web0_cli.md`

## 五、验收标准与执行命令

- `cargo test -p web0_cfg` 通过。
- `./test.sh` 与 `./sh/clippy.sh` 通过。
