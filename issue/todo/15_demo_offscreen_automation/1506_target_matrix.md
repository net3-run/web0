# 1506 10 个目标的出图矩阵与视觉回归

目标包: script, template
目标文件: ./template/app/cross/ci.yml, ./template/app/test/main.nt, ./template/app/AGENTS.md, ./script/targetRun.js, ./script/lib/targetRun.js, ./app/sysinfo/test/main.nt, ./app/sysinfo/test/golden/README.md
前置依赖: 1504, 1505, 1406, 0803, 0903

## 一、闭环目标

同一份视觉测试脚本在 10 个目标上各跑一遍，出 10 组图和一张通过/失败/未跑的表。页面改坏了在哪个目标上坏了一眼可见。AI 开发时先在本机出图自检，提交前由多机把全矩阵跑一遍。

## 二、核心设计与规范要求

1. 脚本与基准图跟着应用走：`app/<名字>/test/main.nt` 是脚本，`test/golden/<target>/` 是每个目标的基准图（1504 的 `golden` 字段按目标取图）。
2. 多机按 `./skill/test.md` 的 `rs.test` 登记：macOS arm64 一台出 macOS arm64 与 macOS x86-64，Windows x64 与 arm64 各一台，Linux x64 与 arm64 各一台，Android 与 iOS 各一台真机。没有真机的目标走容器（1406）。
3. 没跑就是没跑：目标的主机没登记、客户端没装、脚本中途挂了，表里记「未跑」或「失败」与原因，不记通过。
4. `bun script/targetRun.js --app app/sysinfo --target all` 是入口，逻辑在 `script/lib/targetRun.js`：按目标列出要跑的主机，把脚本、客户端路径与输出目录交给 `rs.test`，收齐每台机器的 `out/report.md`，汇总成一张表写到 `app/<名字>/test/out/report.md`。
5. 持续集成（`template/app/cross/ci.yml`）：三个桌面系统各一个 runner，`macos-14` 出两个 macOS 目标，`windows-2022` 与 `windows-11-arm` 出两个 Windows 目标，`ubuntu-24.04` 出 Linux x86-64，Linux arm64 用 arm64 的 runner 或容器。矩阵表写进构建产物，保留 30 天。
6. 基准图由人确认后入库：第一次跑把图提交上来，人看过没问题才挪进 `golden/`；以后每次改动只更新变了的目标的图。

## 三、测试

- 汇总逻辑单测：三台机器的结果文件（通过、失败、缺失各一）汇成一张表，计数对得上。
- macOS arm64 先跑通 `app/sysinfo`；其余目标随各自的平台卡与主机到位逐个点亮，表里能看到点亮进度。

## 四、相对参考路径

- ./skill/test.md
- ./skill/bench.md
- ./issue/todo/14_app_scaffold_cli/1406_cross_docker_zigbuild.md

## 五、验收标准与执行命令

- `bun script/targetRun.js --app app/sysinfo --target all` 出一张 10 行的表；macOS arm64 一行通过。
