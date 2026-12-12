# 1608 启动 JS 的 allow：规则表与冻结

目标包: embed
目标文件: ./embed/client/config.h, ./embed/client/config.cc, ./embed/client/policy.cc, ./embed/client/host/runtime.cc, ./embed/client/host/module_loader.cc, ./embed/client/window_mgr.cc
前置依赖: 0206, 1601, 1606

## 一、闭环目标

启动脚本用 `import { allow } from 'web0:app'` 声明来源能有什么权限、能导入哪些模块。规则在第一次建窗之前一条条加，每次编译成一张只读表；第一次建窗之后 `allow` 抛 `StateError`。权限委托、媒体入口与 `web0:` 的导入检查都读同一张表的快照。

## 二、核心设计与规范要求

1. `allow(origin, name_li)`：`origin` 是来源模式字符串，`name_li` 是名字数组（权限名或 `plugin:<模块>`），交给 `web0_policy` 编译。名字或模式写错抛 `Error`，规则不落地；`name_li` 不是数组、元素不是字符串抛 `TypeError`。
2. 规则表在进程里只有一份：`config.cc` 的 `PolicyLock` 守着规则列表与编译后的 `shared_ptr<const Policy>`。写只在主脚本线程，读从任意线程取一份快照，不长时间持锁。
3. 冻结：`WindowManager::Create`/`Adopt` 在第一次建窗前调 `MarkWindowCreated`；之后 `allow`、`name`、`loadPlugin` 都抛 `name` 为 `StateError` 的 `Error`。
4. 初始规则仍是隐式的一条：`app://localhost` 允许 `plugin:*`，没有浏览器权限。`allow` 在其上追加。
5. 一次错误的 `allow` 不改变已有表：`RebuildPolicy` 先编译候选规则，成功才替换快照。
6. 页面侧的内置模块与能力裁剪是 1603；调用者身份、`win:*` 与导航去向是 1602。本卡只做规则表本身。

## 三、测试

- `allow('https://example.com', ['geolocation'])` 编译通过；页面请求地理定位的端到端留给后续卡。
- `allow('app://localhost', ['no-such-name'])` 抛 `Error`，已有规则仍生效。
- `allow('app://localhost', [1])` 抛 `TypeError`。
- 建第一个窗口之后 `allow` 抛 `StateError`。
- 同一进程里多条规则并存；`plugin:example` 只放行被点名的模块。
- 全量：`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

## 四、相对参考路径

- `./embed/client/config.h`
- `./embed/client/config.cc`
- `./embed/client/policy.cc`
- `./embed/client/host/runtime.cc`
- `./embed/rust/policy/src/lib.rs`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 构建通过。
- 上述规则、错误与冻结用例全过；`./test.sh` 与 `./sh/clippy.sh` 通过。
