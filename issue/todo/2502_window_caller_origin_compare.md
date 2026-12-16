# 2502 窗口调用的调用者校验去 URL 解析

目标包: embed/client
目标文件: ./embed/client/window_mgr.cc, ./embed/client/window_mgr.h, ./embed/client/window.h, ./embed/client/host_service_ui.cc, ./embed/plugin/plugin_host_test.cc
前置依赖: 1301, 1704, 1808

## 一、闭环目标

页面与 worker 的每一次窗口调用都经过 `CallerOf`：把调用者带来的 origin 串重新解析成 `GURL`、重建 `url::Origin`，再取策略快照做线性规则走查。拖拽按 pointer 事件驱动 `move`，每秒两百次以上，每次都付一遍 URL 规范化。页面调用者的校验本质只是「调用方的 origin 串等于该 frame 公布的 origin 串」，一次比较就够。本卡把这层校验降成字符串比较，语义不变，伪造的 origin 照旧被拒。

## 二、核心设计与规范要求

1. `PublishFrame` 本来就有 `origin.Serialize()` 的产物，把它存进 `Entry` 与 `PendingFrame`，作为该 frame 公布的 origin 串。
2. `CallerOf` 的页面路径：`caller.origin` 以 `string_view` 与公布的串比较，不等即拒；`WindowCaller` 引用公布的串。删掉 `OriginOf` 的 `GURL` 解析。宿主路径不变。
3. worker 路径：`grant_table` 已有 token 到窗口与 origin 串的映射，直查替代 `FindByOrigin` 的全窗遍历。
4. `Allow` 到 `IsTrustedOrigin` 的链上只取一次 `PolicySnapshot()`。不缓存 trusted 位：dev 热重启会重建策略表，失效没有安全的落点。
5. `PageMayAct` 同样改成比较公布的串。

## 三、测试

- `web0_plugin_host_test`：现有窗口服务用例全绿。增补负例：导航到别的 origin 之后，带着旧 origin 串的调用被拒；origin 串正确而 frame token 不对的调用被拒。
- 端到端：拖拽位置正确。

## 四、相对参考路径

- ./embed/client/window_mgr.cc:94
- ./embed/client/window_mgr.cc:574
- ./embed/client/window_mgr.cc:583
- ./embed/client/window_mgr.cc:631
- ./embed/client/window.h:461
- ./embed/client/host_service_ui.cc:124
- ./embed/plugin/grant_table.cc

## 五、验收标准与执行命令

- `ninja -C engine/out/<构建键> web0:web0_plugin_host_test` 全绿，`./test.sh` 全绿。
- 拖拽期间 UI 线程上不再出现 `url::Origin::Create`，每次页面窗口调用省一次 URL 规范化。
