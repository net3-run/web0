# 0610 遥测与实验框架剔除 patch/telemetryTrim.js

目标包: patch
目标文件: ./patch/telemetryTrim.js
前置依赖: 0201, 0401

## 一、闭环目标

客户端不上报指标、不做实验。把 field trial 同步、UMA 与 UKM 的上报通道和它们依赖的实验框架从 `//content` 的构建闭包里摘掉，这些组件都没有开关。

## 二、核心设计与规范要求

1. 依赖链，2026-12-08 用 `gn path` 实测，括号内是闭包里的目标文件数：
   - `//components/variations`（47）：`content/public/browser/BUILD.gn:639` 拉入，`services/network/BUILD.gn:382` 另拉它的网络部分。field trial 同步的源文件在 `content/browser/BUILD.gn:1005`。
   - UKM（15）：`content/browser/BUILD.gn:201`。
   - UMA 的渲染进程侧（92）：`content/renderer/BUILD.gn:237`。
   - 指标协议（35）与 `services/metrics`：`third_party/blink/public/common/BUILD.gn:328`、`content/browser/BUILD.gn:296`、`services/resource_coordinator/public/mojom/BUILD.gn:23`、`media/mojo/services/BUILD.gn:105`。
2. 手法：`remove` 掉 `BUILD.gn` 里的依赖行，公开头仍被引用的入口补最小空实现。指标记录的调用点散布全仓，`//base` 里的直方图留着不动，只摘上报通道、协议生成与实验框架。
3. field trial 的创建接口保留，客户端自己的特性开关靠它；只摘同步、种子解析与安全配置的下发。
4. protobuf 的完整运行时另有来源，`components/sync` 的协议、`net/cert` 的根证书协议与 Dawn 的 IR 协议，不随本卡消失，归 0611。
5. 先核实：摘掉 `services/metrics/public/mojom` 之后 `services/resource_coordinator` 还能不能链接，不能就给它一个空实现。
6. 规则登记进 `patch/lib/ruleRegistry.js`，与 0611 改同一个文件时按登记顺序链式套用。

## 三、测试

- 闭包里 `components/variations`、`components/ukm`、`services/metrics`、`third_party/metrics_proto` 的目标文件数都是 0。
- 客户端运行 10 分钟，不向谷歌的指标与实验域名发请求。
- 直方图仍能在本地读到，DevTools 里与指标无关的面板正常。

## 四、相对参考路径

- `./engine/src/content/public/browser/BUILD.gn:639`
- `./engine/src/content/browser/BUILD.gn:201`
- `./engine/src/content/browser/BUILD.gn:296`
- `./engine/src/content/browser/BUILD.gn:1005`
- `./engine/src/content/renderer/BUILD.gn:237`
- `./engine/src/third_party/blink/public/common/BUILD.gn:328`
- `./engine/src/services/resource_coordinator/public/mojom/BUILD.gn:23`
- `./engine/src/media/mojo/services/BUILD.gn:105`
- `./engine/src/services/network/BUILD.gn:382`

## 五、验收标准与执行命令

- `bun patch.js --check` 通过，telemetryTrim 的规则处于同一状态。
- 按 0401 第 6 条的方法数闭包，上述四个目录为 0，体积差登记到 `issue/index.md` 第九节。
