# 0207 配置读取迁到 Rust

目标包: embed, web0_conf
目标文件: ./embed/rust/conf/src/lib.rs, ./embed/rust/conf/src/error.rs, ./embed/rust/conf/src/parse.rs, ./embed/rust/conf/tests/conf.rs, ./embed/rust/conf/Cargo.toml, ./embed/rust/conf/README.mdt, ./embed/rust/conf/i18n/zh/README.md, ./embed/include/web0_conf.h, ./embed/client/config.h, ./embed/client/config.cc, ./embed/BUILD.gn, ./Cargo.toml, ./Cargo.lock
前置依赖: 0205, 0206

## 一、闭环目标

`client.json` 的解析、默认值与校验从 C++ 挪到树内 crate `web0_conf`。C++ 只剩一层：把结果里的路径与网址交给 `//base` 与 `//url`。校验从此有 `cargo test` 直接覆盖，新增配置项不再改 C++。

## 二、核心设计与规范要求

1. 解析用树里已有的 `serde_json_lenient`，它认 `//`、`/* */` 注释与尾逗号，正是 0202 定下的 `client.json` 写法。解析器不自己写。
2. 结果是一张平的 C 结构，键、类型、值与错误列表都在里面，`config.cc` 只读它。相对路径以配置文件所在目录为起点、`GURL` 的构造与页面的解析留在 C++，它们依赖 `//base` 与 `//url`。
3. 对外的行为一个字不变：允许的键、默认值、命令行覆盖配置文件、测试模式的取值，以及出错时退出码 2 和 `web0: <文件>: <原因>` 的一行。0202 与 0206 验收过的出错用例逐条照跑。
4. 错误在 `error.rs` 里定义，每条带上键的路径，C++ 只负责在最前面写上文件名。
5. 其余照总纲第三节第 9 条：树内 crate，依赖只取树里已有的，不 `unwrap`，不 `panic`。
6. 应用的清单 `web0.nt` 是 NestedText，由 `web0_cfg` 读。清单进客户端是 1601 的事，本卡只管 `client.json`。

## 三、测试

- `cargo test -p web0_conf`：每个键的合法取值、缺省值、类型不对、未知键不报错（留给以后的版本）、注释与尾逗号。
- 端到端：0202、0204、0206 用过的配置用例逐条重跑，结果与迁移前一致。

## 四、相对参考路径

- `./engine/src/third_party/rust/chromium_crates_io/vendor/serde_json_lenient-v0_2/src/lib.rs:4`
- `./engine/src/base/json/json_reader.h:1`
- `./embed/client/config.cc:1`

## 五、验收标准与执行命令

- `bun script/build.js`、`gn check //web0:web0_client`、`./test.sh`、`./sh/clippy.sh` 通过，`cargo test -p web0_conf` 全绿，迁移前的配置用例结果不变。
