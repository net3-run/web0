# 1506 10 个目标的出图矩阵与视觉回归

目标包: script, template, web0_app_sysinfo
目标文件: ./script/targetRun.js, ./script/lib/targetRun.js, ./script/targetRun.test.js, ./template/app/cross/ci.yml, ./template/app/test/main.nt, ./template/app/AGENTS.md, ./app/sysinfo/test/main.nt, ./app/sysinfo/test/golden/README.md
前置依赖: 1504, 1505, 1406, 0803, 0903

## 一、闭环目标

同一份视觉测试脚本在 10 个目标上各跑一遍，出 10 组图与一张通过/失败/未跑的表；页面在哪个目标上坏了一眼可见。AI 先在本机出图自检，提交前由多机把全矩阵跑一遍。

## 二、核心设计与规范要求

1. 脚本与基准图跟着应用走：`app/<名字>/test/main.nt` 是脚本，`test/golden/<target>/` 是每个目标的基准图；1504 的 `golden` 字段按目标取图。第一次跑出的图由人确认后才进 `golden/`，以后只更新变了的目标。
2. 入口 `bun script/targetRun.js --app app/sysinfo --target all --out app/sysinfo/test/out`，逻辑在 `script/lib/targetRun.js`：
   - 读 `web0.nt` 的 `id`/`name`，按目标列出要跑的主机；
   - 把脚本、客户端路径、输出目录交给 `rs.test`（或直接 SSH）跑 `web0-cdp run`；
   - 收齐每台机器的 `report.md`，汇总成一张表写到 `app/<名字>/test/out/report.md`，并打印每行的通过/失败/未跑与原因。
3. 主机矩阵按 `./skill/test.md` 的 `rs.test` 登记，7 台机器覆盖 10 个目标：macOS arm64（出 arm64，x64 用 Rosetta 或第二台）、Windows x64、Windows arm64、Linux x64、Linux arm64、Android 真机/模拟器、iOS 真机/模拟器。Android 与 iOS 用模拟器或真机，不用 Docker：容器没有 GUI 与 GPU，跑不了这两端的截图；Docker 只用于 1406 的交叉编译。
4. 「没跑就是没跑」：主机没登记、客户端没装、`web0-cdp` 起不来、脚本中途挂了，表里记「未跑」或「失败」与原因，不记通过。整表退出码：有失败行非零；全部未跑也算失败（非零），只有全过才是 0。
5. CI（`template/app/cross/ci.yml`，1406 创建、本卡补矩阵）：三个桌面系统各一个 runner。`macos-14` 是 arm64，macOS x64 目标用 `macos-13`（x64）或 Rosetta；`windows-2022` 与 `windows-11-arm` 出两个 Windows 目标；`ubuntu-24.04` 出 Linux x64，Linux arm64 用 arm64 runner 或容器构建后到 arm64 机器上跑。矩阵表与截图作为构建产物保留 30 天。
6. 汇总逻辑是纯函数：输入每台机器的 `report.md`（或结构化 `result.nt`），输出表格行与总计；缺文件算「未跑」，解析失败算「失败」并带错误文本。表里一行一个目标，列是目标、客户端版本、通过/失败/未跑、截图数、差异比例、耗时、原因。
7. 本机先行：macOS arm64 一行先跑通 `app/sysinfo`，其余目标随 0803/0903/1004/1104 与主机逐个点亮；表里能看出点亮进度。
8. 不改 1505 的页面与 1504 的脚本格式；本卡只加调度、汇总、基准图与 CI 矩阵。`app/sysinfo/test/main.nt` 已存在，若脚本要按目标改 `size`/`dpr`，在汇总器里覆盖，不改原脚本。

## 三、测试

- `script/targetRun.test.js`：三台机器的结果文件（通过、失败、缺失各一）汇成一张表，计数、原因与退出码都对；同一目标重复结果取最后一条并警告。
- macOS arm64 先跑通 `app/sysinfo`：`bun script/targetRun.js --app app/sysinfo --target mac-arm64 --out app/sysinfo/test/out` 出一行通过，截图在 `out/`，基准图缺失时按 `--update-golden` 写入候补目录而不是直接覆盖。
- 其余目标随主机到位逐个点亮；每次点亮的行与原因写进表里，不手工改表。
- CI 模板静态检查：矩阵含 10 个目标，`latest` 之类浮动版本不出现，secrets 不含明文。

## 四、相对参考路径

- ./skill/test.md
- ./skill/bench.md
- ./issue/todo/14_app_scaffold_cli/1406_cross_docker_zigbuild.md
- ./app/sysinfo/test/main.nt
- ./script/targetRun.js

## 五、验收标准与执行命令

- `bun test targetRun`（或 `./test.sh`）全绿。
- `bun script/targetRun.js --app app/sysinfo --target mac-arm64 --out app/sysinfo/test/out` 在本机出一行：有客户端走 `--app`，没有走 `--chrome`（页面用假数据源）；1501/1502 未落地时只跑 `--chrome`，通过与否都如实记录。
- 10 行全表是 CI/人工步骤：7 台主机按 `./skill/test.md` 登记后跑 `--target all`；本机只验收 macOS arm64 一行。

### 甄别记录（2026-12-12）

- 分类 **B**：汇总脚本与单测本机可做，但「10 个目标各跑一遍」必须 Windows/Linux/Android/iOS 的构建、真机或模拟器与多机调度；本机只能点亮 macOS arm64 一行。
- 前提核对：`script/targetRun.js` 与 `script/lib/targetRun.js` 不存在，属本卡新增；`app/sysinfo/test/main.nt` 已存在；`app/sysinfo/test/golden/` 与 `test/out/` 都不存在，属本卡新增；`template/app/` 与 `template/app/cross/ci.yml` 还不存在（1406/1407 创建）；`rs.test` 本机没有安装（`~/.config/action/test.js` 在，命令行不在 PATH），多机调度要么先 `bun i -g @i18n.site/rs.action`，要么本卡直接用 SSH；`app/sysinfo` 没有根启动脚本，1504 的 `--app` 会生成临时 `main.js`，本卡沿用，不另造入口。
- 依赖现状：1505 已归档，1504 未完成；1406、0803、0903 未完成，1004/1104 未完成（不在前置里但目标需要）；所以先做汇总器与 macOS arm64 一行，其余目标等平台卡。
- 修订：删掉「没有真机的目标走容器」——Android/iOS 不能靠 Docker 跑截图，改成模拟器/真机；`macos-14` 不是 x64，macOS x64 补 `macos-13` 或 Rosetta；补 `--update-golden` 的候补目录流程与「未跑也算失败」的退出码；验收拆成本机一行与 CI 全表。
- 顺序：先做汇总器与单测（本机，纯 Bun），再用 1504 的 `--chrome` 在 macOS 上出一行（不依赖客户端），最后等 1501/1502 与各平台客户端点亮其余九行。
