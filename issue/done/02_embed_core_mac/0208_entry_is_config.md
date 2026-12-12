# 0208 入口即配置：删除 client.json 与 --config

目标包: embed
目标文件: ./embed/client/config.h, ./embed/client/config.cc, ./embed/client/content_main_delegate.cc, ./embed/client/browser_main_parts.cc, ./embed/BUILD.gn, ./embed/include/web0_conf.h, ./embed/rust/conf/
前置依赖: 0207, 1601

## 一、闭环目标

应用只有一份配置，就是启动脚本本身：入口是一个 JS 文件，它的目录就是站点 `app://localhost/` 的根。`client.json`、`--config` 与 `web0_conf` 全部删除，客户端不再读第二份文件。页面不再是命令行入口：加载哪个 HTML、开什么窗口，都由启动脚本 `import { open } from 'web0:window'` 后调 `open` 决定（1607）。应用名、插件与权限由 1606、1602、1603 的接口设置。

## 二、核心设计与规范要求

1. 命令行只留位置参数与 `--test`、`--window-size`、`--frameless`、`--fullscreen`。第一个位置参数必须是 `.js` 或 `.mjs`，其余位置参数进 `arg_li`；不是启动脚本就报错，退出码 2。
2. 没有位置参数时用默认入口 `main.js`：先找工作目录，再找可执行文件旁边；两处都没有就报错，退出码 2。`--test` 只接受启动脚本。
3. 启动脚本的目录就是站点根：`Site::Open(entry.DirName())`，入口网址是 `app://localhost/<文件名>`。脚本运行之后不再改站点根：静态 `import` 的解析在代码跑起来之前就发生了。
4. `Config` 收成运行期状态：`start_script`、`arg_li`、`name`、`site`、`window`、`policy`、`test`。`start_li`、`plugin_li`、`dir` 与从文件读配置的路径全部删除；入口打不开时退出码是 2，错误一行写到标准错误。
5. 删除 `embed/rust/conf/`、`embed/include/web0_conf.h`、GN 的 `rust_static_library("conf")` 与 `web0_client` 对它的依赖，Cargo 的工作区随之少一个 crate。
6. 客户端启动时不再从配置加载插件：`PluginHost::Load` 的调用点移到 1606 的 `import { loadPlugin } from 'web0:app'`。在此之前进程不加载任何插件。
7. `web0_cfg` 不再生成 `client.json`：`Client`、`client_json()` 与 `Manifest.window` 删除，`start` 缺省改为 `main.js`。这一步在 1408 落地。
8. 文档：README 的「配置文件」一节删除；「运行客户端」改成「入口只有一个启动脚本，默认 `main.js`」；窗口与页面由 `web0:window` 的 `open` 加载。

## 三、测试

- 默认入口：工作目录有 `main.js` 时不带参数启动，相对 `import` 走 `app://localhost/`，`import.meta.url` 是 `app://localhost/main.js`。
- 显式入口：`web0 /path/main.js a b` 跑脚本，`a`、`b` 进 `arg_li`；入口之后的参数不再当页面。
- 默认入口缺失：在一个没有 `main.js` 的目录运行，退出码 2，一行 `web0: no main.js: ...`。
- 非脚本入口：`web0 index.html` 退出码 2，一行 `web0: ... is not a startup script`。
- `--test main.js` 跑脚本并转发日志；`--test` 不带值报错；`--test index.html` 报不是启动脚本。
- 站点根：`main.js` 里的相对 `import`、动态 `import()` 与页面里的 `fetch('./x')` 都在入口目录内解析；`../` 跑出目录被拒。
- 开窗：`import { open } from 'web0:window'`，`await open({ url: 'index.html' })` 得到 `{ id }`，页面加载，关掉后客户端退出 0（1607）。
- 全量：`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`、`bun script/build.js`。

## 四、相对参考路径

- `./embed/client/config.h`
- `./embed/client/config.cc`
- `./embed/client/content_main_delegate.cc`
- `./embed/client/site.h`
- `./embed/client/host/host_thread.cc`

## 五、验收标准与执行命令

- `bun script/build.js` 通过。
- `engine/src/buildtools/mac/gn --root=engine/src check engine/out/<build_key> //web0:web0_client` 零错误。
- 上述默认入口、显式入口、错误与开窗用例全过；`./test.sh` 与 `./sh/clippy.sh` 通过。
