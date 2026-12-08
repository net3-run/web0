# 1504 `web0-cdp run`：离屏启动与脚本化视觉测试

目标包: web0_cdp
目标文件: ./crate/dev/cdp/src/main.rs, ./crate/dev/cdp/src/launch.rs, ./crate/dev/cdp/src/spec.rs, ./crate/dev/cdp/src/compare.rs, ./crate/dev/cdp/tests/run.rs, ./template/app/test/main.nt, ./template/app/AGENTS.md
前置依赖: 1501, 1502, 1503

## 一、闭环目标

一条命令把一个页面从头到尾走一遍并留下图：`web0-cdp run test/main.nt --app <web0.app> --out out/`。脚本里写打开哪个页面、等多久、点什么、输什么、在哪里截图、求值的结果应该是什么；跑完得到一组 PNG 和一张通过/失败的表。AI 开发时就走这三步：改页面、跑脚本、看图。

## 二、核心设计与规范要求

1. 脚本是 NestedText，与清单同一个写法（`serde_nt`），一个步骤一项：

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

   步骤的种类只有六种：`open`、`wait`（选择器出现）与 `wait_ms`、`shot`、`eval` 带 `expect`、`click`、`type`。够用再加，不做成图灵完备的脚本语言。
2. `launch.rs` 管进程：以 `--offscreen --remote-debugging-port=0 --size=<尺寸>` 起客户端，从标准错误或 `DevToolsActivePort` 读端口，等 `/json/list` 出现页面；跑完或出错都关掉进程，不留孤儿。子进程的环境变量 `WEB0_DEVTOOLS_PORT`… 不需要，端口一律从输出读。
3. 截图走 `Page.captureScreenshot`（1501 开着 `devtools`），`Emulation.setDeviceMetricsOverride` 设 `size` 与 `dpr`，所以同一个脚本在任何目标的宿主机上出同一尺寸的图。
4. 比对（`compare.rs`）：`shot` 可以带 `golden: <文件>`，与基准图逐像素算差异比例，阈值写在脚本里（默认 0.5%），因为字体光栅化各平台不同。差异图（不同的像素标红）写到 `out/`，一眼看出坏在哪。
5. 报告：`out/report.md` 一张表（步骤、结果、耗时、差异比例），标准输出只打一行结论与路径；退出码 0 全过，非零时有失败步骤。
6. 没有客户端也能跑：`--app` 换成 `--chrome` 时用系统 Chrome 的 headless 起同样的端点，页面开发阶段（1505 的假数据源）就能写视觉测试。
7. 模板 `template/app/test/main.nt` 与 `template/app/AGENTS.md`（1407 内嵌）把这套用法写给应用的 AI：怎么起、怎么截图、怎么看差异图。

## 三、测试

- 脚本解析：六种步骤各自的必填项与类型错误都有错误文本。
- 用系统 Chrome 跑一份临时脚本：两个 `shot`、一个带 `expect` 的 `eval`、一个 `click` 加 `type`，全部通过；把 `expect` 改错后报告指出是哪一步。
- 比对：同一张图差异 0；改动 1% 像素后超过阈值判失败，并写出差异图。
- 进程管理：脚本中途出错后没有残留的客户端进程。

## 四、相对参考路径

- ./skill/rust.md
- ./crate/tool/cfg/src/manifest.rs
- ./template/app/cross/ci.yml

## 五、验收标准与执行命令

- `cargo test -p web0_cdp` 全绿；对 macOS 客户端跑 `template/app/test/main.nt` 出图并通过。
