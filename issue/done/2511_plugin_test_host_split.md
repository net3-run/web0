# 2511 plugin_test_host 按职责拆分

目标包: web0_plugin_test_host
目标文件: ./crate/sdk/plugin_test_host/src/lib.rs, ./crate/sdk/plugin_test_host/src/state.rs, ./crate/sdk/plugin_test_host/src/value.rs, ./crate/sdk/plugin_test_host/src/handle.rs, ./crate/sdk/plugin_test_host/src/buffer.rs, ./crate/sdk/plugin_test_host/src/future.rs, ./crate/sdk/plugin_test_host/src/window.rs, ./crate/sdk/plugin_test_host/src/channel.rs
前置依赖: 1806

## 一、闭环目标

`plugin_test_host` 是被 `web0_plugin`、`web0_plugin_tray`、`web0_app_sysinfo` 等测试 crate 链接的公共假宿主，单文件 2704 行，揉了七类正交职责，全部 `pub` 平铺在一个命名空间里。1806 只拆了生产码，测试夹具没动。

## 二、核心设计与规范要求

1. 按「状态与探针计数」「值表与 obj、arr 族」「句柄与资源族」「buffer 与 pin 族」「future 与 waker 族」「窗口、ui_post 与 call_take 族」「channel 与方法族」拆成七个模块文件，`lib.rs` 只留测试入口与模块声明。
2. 不做二次导出：下游测试 crate 直接从具体模块 `use`，各处导入随之改到模块路径。
3. 纪律照 1806：先纯移动，保证 `git diff -M` 可审；清理单列最后一步。

## 三、测试

- 五个下游测试 crate 的用例数与结果不变；`cargo test -p web0_plugin_test_host` 通过。

## 四、相对参考路径

- ./crate/sdk/plugin_test_host/src/lib.rs
- ./issue/done/1806_monolith_split_plugin_and_host.md

## 五、验收标准与执行命令

- 单文件均低于 650 行，与 1806 同一口径。
- `./test.sh`、`./sh/clippy.sh` 全过。
