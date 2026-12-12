# P11 iOS 客户端（无 JIT）

甄别（2026-12-12）：A 0 张、B 3 张（1102、1103、1104）、C 1 张（1101）、D 0 张（1103 的真机签名另需开发者账号，按 D 段处理）；1101 的补丁规则与 `gn gen` 是本机可做的 A 段，但它的验收含 iPhoneOS 全量重编，所以整卡归入 C。当前 `gn gen` 到 iOS 目标还过不去（`use_blink` 未写、`components_unittests` 重复输出），先做 1101。

本工期交付 iOS（aarch64 真机与 arm64 模拟器）客户端，用 Blink、不开 JIT：1101 真机探针先出 go/no-go——单进程多线程、`v8_enable_lite_mode`、补丁逐站点剪除 BrowserEngineKit 与 BrowserEngineCore、部署目标保持上游的 26.0，结论写入 `issue/ios_probe.md`，结论出来之前其余卡不开工。go 后交付 1102 的客户端自有 UIViewController 与 Metal 宿主（UIKit 主循环不换泵）、1103 的 `ios_app_bundle` 打包与插件 framework、1104 的回归与基线。文本输入保留 iPhone 的 `UITextInput` 实现并摘掉框架钩子，不走 tvOS 的取巧路径。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 1101 | [真机探针：单进程无 JIT](./1101_ios_probe_single_process.md) | 0202, 0403, 0502, 0503 |
| 1102 | [iOS UIView 与 Metal 宿主](./1102_ios_uiview_metal.md) | 1101 |
| 1103 | [App 打包与插件 framework](./1103_ios_app_plugin_framework.md) | 0404, 1102 |
| 1104 | [iOS 回归与基准](./1104_ios_client_verify.md) | 1103, 0309 |
