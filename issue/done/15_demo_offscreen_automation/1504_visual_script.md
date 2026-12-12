# 1504 `web0-cdp run`：离屏启动与脚本化视觉测试

目标包: web0_cdp
目标文件: ./crate/dev/cdp/Cargo.toml, ./crate/dev/cdp/src/main.rs, ./crate/dev/cdp/src/cmd.rs, ./crate/dev/cdp/src/launch.rs, ./crate/dev/cdp/src/spec.rs, ./crate/dev/cdp/src/compare.rs, ./crate/dev/cdp/src/server.rs, ./crate/dev/cdp/tests/run.rs, ./template/app/test/main.nt, ./template/app/AGENTS.md
前置依赖: 1501, 1502, 1503

## 一、闭环目标

一条命令把一个页面从头到尾走一遍并留下图：`web0-cdp run test/main.nt --app <web0.app> --out out/`。脚本写打开哪个页面、等多久、点什么、输什么、在哪里截图、求值结果应该是什么；跑完得到一组 PNG 与一张通过/失败的表。AI 开发时只走三步：改页面、跑脚本、看图。

## 二、核心设计与规范要求

1. 脚本是 NestedText（`serde_nt`），一个步骤一项；步骤只有六种，够用再加，不做图灵完备：

   ```text
   open: index.html
   size: 1280x800
   dpr: 2
   step_li:
     - wait: .cpu-grid
     - shot: cpu.png
     - eval: document.title
       expect: sysinfo
     - click: .sort-memory
     - wait_ms: 300
     - type: "#filter"
       text: chrome
   ```

2. 启动（`launch.rs`）分两条路：
   - `--app <bundle|dir>`：客户端入口必须是启动脚本。bundle 约定 `<bundle>/Contents/Resources/app/main.js`，目录约定 `<dir>/main.js`；`--entry <file>` 可覆盖。目录里没有启动脚本时，在**应用目录内**生成一个临时 `main.js`（站点根就是它的目录），内容按 `web0.nt`：`loadPlugin(plugin_li)`、`allow('app://localhost', ['plugin:*'])`、`open({ url: '<ui_dir>/<open>', width, height, cap_li: ['win:read', 'win:write'] })`；退出时删除。目录不可写时要求 `--entry`，不把脚本写到站点根之外（那样 `app://localhost` 加载不到页面）。
   - 启动参数是 `web0 <启动脚本> --offscreen --remote-debugging-port=0 --user-data-dir=<临时目录> --size=<尺寸>`；从标准错误或 `<临时目录>/DevToolsActivePort` 读端口，轮询 `/json/list` 直到目标出现；超时 15 秒。跑完、出错、Ctrl-C 都杀掉整个进程组，不留孤儿。
   - `--chrome`：用系统 Chrome headless；`server.rs` 在回环上起静态服务，根是应用的 `ui_dir`（默认 `ui`），补对 `.js`/`.css`/`.html`/图片的 MIME，`open` 映射到 `http://127.0.0.1:<端口>/<open>`。不用 `file://`：`file://` 的模块导入被 CORS 拦下（`issue/index.md` 第八节第 31 条）。Chrome 里没有 `web0:` 插件，页面按 1505 的 `ui/source.js` 回退到假数据源。`--chrome` 与 `--app` 互斥，必须给一个。
3. 截图走 `Page.captureScreenshot`（1501 的 `devtools`），`Emulation.setDeviceMetricsOverride` 设 `size` 与 `dpr`，同一脚本在任何宿主上出同一尺寸的图。`click` 用 `Input.dispatchMouseEvent` 的 press/release，`type` 用 `Input.insertText`；`wait` 轮询 `Runtime.evaluate('!!document.querySelector(...)')`，间隔 100 毫秒，超时 15 秒。
4. 比对（`compare.rs`）：`shot` 可带 `golden: <文件>`，与基准图逐像素算差异比例，阈值写在脚本里（默认 0.5%），字体光栅化差异各平台不同，阈值按平台可覆盖。差异图把不同像素标红，写到 `out/`，一眼看出坏在哪。PNG 解码用 `image` 的 png 特性。
5. 报告：`out/report.md` 一张表（步骤、结果、耗时、差异比例），标准输出只打一行结论与路径；退出码 0 全过，2 参数/脚本错，3 浏览器连不上，4 有失败步骤。
6. 没有客户端也能跑：`--chrome` 用系统 Chrome 的 headless 起同样的端点，页面开发阶段（1505 的假数据源）就能写视觉测试；这是本卡的本机验收路径。
7. 模板 `template/app/test/main.nt` 与 `template/app/AGENTS.md` 由本卡创建，1407 的 `web0 new` 随模板复制：把用法写给应用的 AI，怎么起、怎么截图、怎么看差异图；`AGENTS.md` 只写命令与判读，不重复 1504 的设计。
8. `main.rs` 的现有 `eval`/`screenshot` 子命令保留，新增 `run`；三者共用 `conn.rs` 的连接与 `cmd.rs` 的参数解析，不复制客户端代码。

## 三、测试

- 脚本解析：六种步骤各自的必填项与类型错误都有错误文本；未知步骤、`expect` 用错类型、`shot` 没文件名都失败。
- 用系统 Chrome 跑一份临时脚本：两个 `shot`、一个带 `expect` 的 `eval`、一个 `click` 加 `type`，全部通过；把 `expect` 改错后报告指出是哪一步。
- 比对：同一张图差异 0；改动 1% 像素后超过阈值判失败，并写出差异图；阈值改成 2% 后同一对图通过。
- 进程管理：脚本中途出错、浏览器崩溃、Ctrl-C 三种情况下都没有残留的 Chrome/客户端进程。
- `--app` 的临时启动脚本：在 `app/sysinfo` 目录上生成并删除，页面经 `app://localhost/ui/index.html` 加载；目录只读时报「需要 --entry」。

## 四、相对参考路径

- ./skill/rust.md
- ./crate/tool/cfg/src/manifest.rs
- ./app/sysinfo/test/main.nt
- ./app/sysinfo/ui/source.js
- ./crate/dev/cdp/src/conn.rs

## 五、验收标准与执行命令

- `cargo test -p web0_cdp` 全绿，`./sh/clippy.sh` 零警告。
- `cargo run -p web0_cdp -- run app/sysinfo/test/main.nt --chrome --out /tmp/web0-run` 在本机通过（系统 Chrome 已安装），报告与截图都在 `/tmp/web0-run/`。
- `--app` 对客户端的一条在 1501/1502 归档后人工验收：`cargo run -p web0_cdp -- run app/sysinfo/test/main.nt --app <web0.app> --out /tmp/web0-run-app`。

### 甄别记录（2026-12-12）

- 分类 **A**：`web0_cdp` 是纯 Rust 包，测试与 `--chrome` 路径本机可跑，不重编引擎、不需要其它平台；`--app` 的客户端一条等 1501/1502。
- 前提核对：1503 已归档，`crate/dev/cdp` 现在只有 `eval`/`screenshot`，没有 `run`，目标文件里的 `launch.rs`/`spec.rs`/`compare.rs` 都是新增；`app/sysinfo/test/main.nt` 已存在且正是这套六步格式；`app/sysinfo` 没有根 `main.js`，`web0.nt` 的 `start` 还是 `index.html`，所以 `--app`/`--chrome` 都要按第 2 条生成或服务页面；客户端入口必须是启动脚本（`config.cc` 的 `IsScriptText`），卡里原先直接拿页面当入口的写法不成立；`file://` 不能加载 ES 模块（`issue/index.md` 第 31 条），`--chrome` 必须起回环 HTTP 服务；系统 Chrome 在本机 `/Applications/Google Chrome.app`。
- 依赖现状：1503 已归档；1501、1502 未完成，`--app` 的客户端路径要等它们；`--chrome` 路径现在就能做并验收；`template/app/` 目录由 1407 创建，本卡只建 `test/` 与 `AGENTS.md`。
- 修订：补 `server.rs`（Chrome 的静态服务）；补 `--entry` 与临时启动脚本规则；把 `--app` 的 bundle 布局写成约定（`Contents/Resources/app/main.js`，`Contents/MacOS/plugin/`）；补 `--chrome`/`--app` 互斥、超时、进程组清理与退出码；验收拆成「本机 Chrome」与「1501/1502 后客户端」两条。
- 顺序：先做 `spec.rs`/`compare.rs`/`server.rs` 与 `run` 的命令行（本机，纯 Rust），用 Chrome 跑通 `app/sysinfo/test/main.nt`；再等 1501/1502 接 `--app`；`template/app/test/main.nt` 与 `AGENTS.md` 随后补。
