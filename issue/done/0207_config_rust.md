# 0207 配置读取迁到 Rust

2026-12-10 追加：入口改成一个 JS 文件之后，`client.json`、`web0_conf` 与这份解析器已在 0208 中删除。本卡保留为当时的记录，不再是当前设计。

目标包: embed, web0_conf
目标文件: ./embed/rust/conf/src/lib.rs, ./embed/rust/conf/src/error.rs, ./embed/rust/conf/src/parse.rs, ./embed/rust/conf/tests/conf.rs, ./embed/rust/conf/tests/ffi.rs, ./embed/rust/conf/Cargo.toml, ./embed/rust/conf/README.mdt, ./embed/rust/conf/i18n/zh/README.md, ./embed/include/web0_conf.h, ./embed/client/config.h, ./embed/client/config.cc, ./embed/client/window.cc, ./embed/BUILD.gn, ./Cargo.toml, ./Cargo.lock
前置依赖: 0205, 0206

## 一、闭环目标

`client.json` 的解析、默认值与校验从 C++ 挪到树内 crate `web0_conf`。C++ 只剩一层：把结果里的路径与网址交给 `//base` 与 `//url`。校验从此有 `cargo test` 直接覆盖，新增配置项不再改 C++。

这一版同时按新的应用模型收窄配置：权限与模块导入的规则改由启动脚本的 `import { allow } from 'web0:app'` 建立（1602、1603），窗口形态由 `import { open } from 'web0:window'` 决定（1303），所以 `policy`、`origin_li`、`plugin_scheme` 与 `new_window` 从配置里删掉，不保留下向兼容。页面开新窗口改为一律拒绝，1604 由启动脚本的 `new_window` 事件接管。

## 二、核心设计与规范要求

1. 解析用树里已有的 `serde_json`（`engine/src/third_party/rust/serde_json/v1`）。`client.json` 由 `web0_cfg` 生成，是严格 JSON；原来的注释支持（`JSON_PARSE_CHROMIUM_EXTENSIONS`）随配置一起删掉，不再接受。尾逗号原本也没有开，行为不变。UTF-8 BOM 仍然接受，解析前去掉。
2. 结果是一张平的 C 结构，键、类型、值与错误列表都在里面，`config.cc` 只读它。相对路径以配置文件所在目录为起点、`GURL` 的构造与页面的解析留在 C++，它们依赖 `//base` 与 `//url`。
3. 允许的键只剩这些：
   - `name`：客户端名，缺省 `web0`；
   - `app`：站点目录，缺省没有；
   - `start`：入口，脚本或页面；给了 `app` 且没给 `start` 时是站点的根；
   - `plugin_li`：进程加载的插件，缺省空；
   - `window`：隐式单窗口与 `open` 的缺省形态，键是 `width`、`height`、`fullscreen`、`frameless`。

   `policy`、`origin_li`、`plugin_scheme`、`new_window` 一律按未知键报错，错误里点名它们已被启动脚本取代。`plugin_scheme` 固定是 `web0`，不配置。
4. `window.cc` 的 `IsWebContentsCreationOverridden` 改成恒真：页面 `window.open` 拿不到新窗口。1604 的 `new_window` 事件接上之前不做例外，也不留 `new_window` 配置。
5. 错误在 `error.rs` 里定义，每条带上键的路径，C++ 只负责在最前面写上文件名。退出码与 `web0: <文件>: <原因>` 的一行沿用 0202。
6. 其余照总纲第三节第 9 条：树内 crate，依赖只取树里已有的，不 `unwrap`，不 `panic`。GN 的 `rust_static_library("conf")` 只依赖 `//third_party/rust/serde_json/v1:lib`，它的 `deps` 已经带上 `serde`、`serde_core`、`indexmap` 等传递依赖，不再多列。cargo 一侧钉 `serde_json = "=1.0.154"` 并开 `preserve_order`，与树内的版本和 feature 对齐，免得测试用的解析器与客户端链接的不是同一个。
7. 命令行覆盖配置文件的规则不变：`--config`、`--window-size`、`--frameless`、`--fullscreen` 与 `--test` 照旧，优先级在 C++ 里做。
8. 应用的清单 `web0.nt` 是 NestedText，由 `web0_cfg` 读。清单进客户端是 1601 的事，本卡只管 `client.json`；`web0_cfg` 的 `Manifest` 与 `Client` 同步删掉 `plugin_scheme`、`origin_li`，`client.json` 不再写这两个键。

## 三、测试

- `cargo test -p web0_conf`：每个键的合法取值、缺省值、类型不对、未知键（含四个被删的键）报错、空文件、根不是对象、BOM、键名或值里的 NUL、超 i32 的尺寸。
- `cargo test -p web0_conf --test ffi`：合法配置的字符串、空插件列表、错误串非空、非 UTF-8、`len > 0` 的空指针，以及 `web0_conf_free` 的释放路径。
- `cargo test -p web0_cfg`：`client.json` 不再出现被删的键；清单里写它们按未知键报错；其余字段与默认值不变。
- 端到端：0202、0203、0204、0205 用过的配置用例逐条重跑；`new_window` 的用例改成断言页面 `window.open` 返回 `null`，没有新窗口。
- 有意的收紧，迁移前的用例要按新行为改：空的 `app` 或 `start`（含纯空白）和空的插件名改为配置错误；`name` 里含 NUL 也改为错误。旧实现会把空 `app` 当成配置所在目录、空 `start` 当成站点根，并把 NUL 带进 `std::string`。
- 键名里含 NUL（`{"\u0000": 1}`）报 `Error::KeyNul`；C 接口保证错误串非空，不会因为 `CString::new` 失败而退化成空串。

## 四、相对参考路径

- `./engine/src/third_party/rust/serde_json/v1/BUILD.gn`
- `./engine/src/base/json/json_reader.h:1`
- `./embed/client/config.cc:1`
- `./embed/rust/policy/src/ffi.rs:1`

## 五、验收标准与执行命令

- `bun script/build.js`、`gn check //web0:web0_client`、`./test.sh`、`./sh/clippy.sh` 通过，`cargo test -p web0_conf` 全绿，迁移前的配置用例结果不变（`new_window` 除外）。
