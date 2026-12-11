# 1307 窗口、托盘与宿主服务的审查修订

目标包: embed, web0_plugin_tray
目标文件: ./crate/builtin/tray/Cargo.toml, ./crate/builtin/tray/src/lib.rs, ./crate/builtin/tray/src/mac.rs, ./crate/builtin/tray/src/model.rs, ./crate/builtin/tray/src/stub.rs, ./crate/builtin/tray/tests/tray.rs, ./embed/plugin/plugin_context.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/builtin.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc, ./embed/client/window_create.cc, ./embed/client/host_service_ui.cc, ./embed/client/browser_client.cc, ./embed/client/security.cc, ./embed/client/browser_main_parts.cc, ./embed/client/cap.h, ./embed/client/cap.cc, ./embed/client/config.cc, ./embed/platform/native_window.h, ./embed/platform/mac/window_mac.mm, ./embed/plugin/plugin_host_test.cc, ./issue/done/13_window_tray_host/1303_plugin_window.md, ./issue/done/13_window_tray_host/1302_host_service_abi.md, ./issue/ing/13_window_tray_host/1306_demo_pet.md
前置依赖: 1303, 1304, 1305, 0209, 0311

## 一、闭环目标

两个审查会话对 1303/1304/1305（窗口、形态、托盘）与宿主服务、托盘插件的全部意见在本卡收口：托盘 crate 的两个必然故障（ivar 强引用自持、非 macOS 编译失败）与一批资源管理缺陷修掉，BuiltinCall 带异常进 JS 的路径堵住，宿主服务的两份手抄常量与 SetUi 的 drop 线程承诺修掉；随后把窗口侧的重复逻辑、死代码与规范细节一次清掉，并把需要拍板的设计问题单独列出、按默认规则在卡里写死结论（第 23-27 条）。`config.cc` 与 0209 交叠（0209 的开关解析在前，本卡只做钳制常量与 SiteUrl 的合并）；`plugin_context.cc` 与 0311 交叠（0311 在前，本卡以其建好的 v8_util.h 与已改的绑定点为起点）；公共头 v8_util.h/process_id.h 由 0311 建立，本卡只迁移自己文件里的份。

## 二、核心设计与规范要求

除注明外，位置按符号给出，落地时按符号找。

正确性（按严重度排序）：

1. 托盘 ivar 持强引用，清扫永不触发：`crate/builtin/tray/src/mac.rs` 的 TrayTarget 以 `#[ivars = Arc<Core>]` 持 `Arc<Core>` 强引用，UiTray.core 是 `Weak<Core>`，NSStatusItem 到 button 到 target 到 Arc 形成自持，`upgrade()` 永远成功，0.25 秒清扫（SWEEP_AFTER_SECONDS）永不触发；GC 掉 Tray 而未 rm 则图标与 4Hz 定时器永久残留。改法：ivar 改 `Weak<Core>`，fire 时 upgrade 失败即 no-op。
2. stub.rs 引用不存在的模块：`crate/builtin/tray/src/stub.rs` 的 `use crate::state::{Core, MenuRow}` 指向不存在的模块（lib.rs 只声明 `pub mod model`），非 macOS 目标必然编译失败。改 `crate::model`，并在至少一个 Linux 目标 `cargo check -p web0_plugin_tray` 补验。
3. objc2 三依赖未按平台门控：`crate/builtin/tray/Cargo.toml` 的 [dependencies] 里 objc2、objc2-app-kit、objc2-foundation 未放进 `target.'cfg(target_os = "macos")'.dependencies`，非 macOS 构建也编译并链接 AppKit。移入 macOS 专属 target 依赖表。
4. WEB0_TRAY_TEST_NO_UI 用运行时环境变量门控正式路径且静默：mac.rs 的 `ui_off` 以 `var_os("WEB0_TRAY_TEST_NO_UI")` 判定，用户环境误触即托盘静默失效。改编译期门控（option_env! 或 feature），至少 `log::warn`。
5. icon_rm 以 `Arc::as_ptr` 地址作身份：mac.rs 的 `icon_rm` 以 `Arc::as_ptr(core) as usize` 在 icon 表里找，地址被分配器复用时会摘错图标。改 `weak.upgrade()` 后 `Arc::ptr_eq`，或加代次号。
6. drop_icon 半泄漏：mac.rs 的 `drop_icon` 在 `timer == 0 || item == 0` 时直接 return，另一个 Retained 永久泄漏。两个地址分别判空、分别释放。
7. icon_new 失败仍返回 Ok：`crate/builtin/tray/src/lib.rs` 的 `create` 调 `platform::icon_new`（无返回值）后无条件返回 Tray，item 为 0 时后续 iconSet/menuSet 静默 no-op。改法：icon_new 返回 Result 或 bool，失败时 create 报错。
8. BuiltinCall 的 set 分支带着挂起异常继续进 JS：`embed/plugin/plugin_context.cc` 的 `BuiltinCall`。set 分支的 `side` lambda 在 `changes->Get` 失败（页面 getter 抛异常）时返回 true 当作「键缺席」，`||` 链继续对后面的 key 调 Get；其后的 title 读取同样带异常继续。`Invoke` 开头是 `DCHECK(!has_exception())`，debug 构建里后面的 key 若是会进 JS 的属性就命中断言，release 下门在 `StartBuiltinCall` 前拦住、行为正确但过程错误。改法：side 失败时让整条链停下（OpenOptionsOf 与 boundsSet 的 number 已是失败即停，对齐）。这一处与 0311 同文件不同函数：0311 在前且不动 BuiltinCall，本卡以其落好的 v8_util.h 为起点改这里。
9. 托盘图标字节的注释与实际不符：`lib.rs` 的 `icon_set` 注释称字节 stay pinned without a copy，实际 `pixels_of` 在 JS 线程先拷成 `Box<[u8]>`、UI 线程再拷进 NSBitmapImageRep，共两次。改注释与口径；根治（PinnedBuf 跨线程送 run_on_ui）归 0311 的 SDK 缺口登记（其第 31 条 (c)）。1305 卡面的「只做一次拷贝」由 0108 更正（本卡只改代码注释，0108 在前）。

可延后（清理与规范，先修正确性）：

10. 托盘规范项：model.rs 与 mac.rs 的三把锁换 parking_lot（mac.rs 的 ICON_LI、model.rs 的 state 与菜单锁）；`rows_of`/`pixels_of`/`opts_of` 英文复数命名改 `_li` 或单数；每图标一个 4Hz 定时器改共享一个全局 sweep 定时器；sweep 的 drop_icon 不清 CoreState.item 与 target、依赖隐含次序，改显式清理；sweep 定时器里的 AppKit 调用不经 run_on_ui、隐含「宿主 UI 线程即主线程」，加显式主线程断言或改投递；`desc_of` 测试专用入口以 pub 加 expect 进 rlib 公开 API，收窄；tests/tray.rs 的重复断言删一条。（后四项为审查子代理结论，落地时按符号逐个复核。）
11. kEventKindCount 两份要手工同步：`embed/plugin/host_service.h`（约 445 行）与 `host_service.cc`（约 55 行）各一份，现都为 11、与 WEB0_PL_EVENT_ALL = 0x7ff 一致，但改事件表时要同步两处。改法：头里 `std::bit_width(static_cast<uint32_t>(WEB0_PL_EVENT_ALL))`，cc 里 KindBit 改 `1u << kind` 再与 WEB0_PL_EVENT_ALL 相与，删副本。
12. SetUi(nullptr) 的 drop 线程承诺仍差一半：`host_service.cc` 的 `SetUi` 尾部，订阅回调已按上下文 runner 投回（drop_li 循环，无 runner 才就地 drop），但从未运行的 ui_post 块仍在 UI 线程 drop（ui_li 循环里的 `ui_call->drop(ui_call->data)`），与 `web0_plugin.h` 的 ui_post 线程承诺（跑过在 UI 线程 drop、没跑在发起线程 drop）不符。改法：ui_call 的 drop 也有 runner 时投回上下文线程，无 runner 时就地 drop；默认改实现对齐 ABI 注释，成本不合理时改注释并在卡里写明。
13. 死代码：`host_service_ui.cc` 的 RunWindowOp 里 switch 的 kCreate case 不可达（kCreate 在前面已答，注释 "Answered above"）、`ActionOf` 末尾的 return 不可达；`plugin_context.cc` 的 `ForgetBuiltinEvent` 里 `!isolate_` 不可达（注释自述 drop 跑在 isolate 存活的序列上）；`BuiltinCall` 的 "cap" 分支不可达——cap 在模块绑定时以冻结对象为值（`BuiltinPlatformCap`），从不绑成函数。删。
14. host_service.cc 三段逐字雷同：`StartOp`、`PostUiTask`、`Subscribe` 都是查上下文、查 ui_、查 runner、填 HostCaller、AddCallLocked、投递失败回滚。抽 `BeginLocked` 与 `PostCallLocked`。
15. 窗口尺寸钳制多处合一：window_mgr.cc 的 `std::clamp`（kWindowMinWidth/kWindowMaxWidth）、window.cc 的两处（SetContentsBounds 一带与 boundsSet 一路）、config.cc 的一处，抽到 `embed/platform/native_window.h` 的常量旁。config.cc 与 0209 交叠：0209 在前且只动开关解析，本卡落地时以其改完的文件为起点。
16. CapOfName 多处表驱动：window_mgr.cc 的 `CapOf`（五处 `static const CapSet`，value_or 写法）与 window.cc 的三处（optional 写法）；两处写法已分叉，词表封闭，改表驱动合一。`embed/client/cap.h` 的 `CapNames` 改名 `CapNameLi`。
17. 窗口操作的三重校验（应用窗口、能力位、主 frame、受信来源）三处：window.cc 三处 `static const std::optional<CapSet>` 所在的操作入口，合一。
18. window_mgr.cc 的重复块：两连发 `insert_or_assign` 加 `GrantPublish`（约 553-567 行一带）与 NativeWindowEvent 到 WindowEventKind 的 switch，收拢。
19. config.cc 的 `SiteUrl` 与 `window_create.cc` 的 `AppPageUrl` 是同一件事（app 根 URL 的拼装），合一。与第 27 条 (b) 联动：合一后的函数只服务应用窗口与 start_script，网页窗口的相对路径走报错（见第 27 条）。
20. 迁移公共头（本卡侧）：`plugin_context.cc` 的 `StringOf` 与状态码到异常阶梯的 RunEntry 侧迁到 embed/plugin/v8_util.h；`host_service.cc` 的进程内 id 计数器迁到 embed/plugin/process_id.h（两份头由 0311 建立，0311 在前）。
21. 注释与实现不符三处：window.cc 的 SetContentsBounds 只钳尺寸不管出屏；native_window.h 的 ZoomAsked 只看符号；browser_main_parts.cc 的 WindowClosed 实际在管理器释放窗口之后才调（注释称之前）。改正注释。
22. 其余规范：host_service.cc 的 16 毫秒提常量；window_mgr.h 整头包含 window.h 改前置声明；window_mac.mm 的 `Show` 与 `Focus` 逐字相同（约 344、401 行），合一。

设计待定（默认规则：`issue/` 是设计的唯一来源，实现偏离设计时默认改实现对齐设计，成本或风险明显不合理时在卡片里写明理由并改设计文档；每条都已写下结论与理由）：

23. web0:window 的参数序：设计（index.md 第十节第 5 节与 1303 卡面）写 `move(win, [x, y])`、`boundsSet(win, [x, y, width, height])`、`shapeSet(win, opts)`、`on(win, kind, cb)`，没有 ignoreMouse；实现（页面侧与主脚本侧一致）是 `move(x, y, win?)`、`boundsSet({x,y,width,height}, win?)`、`shapeSet(opts, win?)`、`on(kinds, cb, win?)`。结论：改设计文档对齐实现。理由：(i) 实现已按尾随可选目标落在页面与主脚本两个调用面，演示与文档示例按它书写，翻改要动 builtin.cc 名表、plugin_context.cc 与主脚本入口的分发和全部调用点，零行为收益；(ii) 页面的主要调用是操作自己窗口，尾随可省让 pointermove 热路径免取句柄；(iii) 设计自己的拖拽配方（第十节第 5 节 1-2 条）也没让页面传 win，与 `move(win, …)` 自相矛盾。执行：index.md 第十节的文字由 0108 按本条结论改写（0108 的目标文件含 index.md）；1303 卡面第 26-36 行的签名清单由本卡改写。
24. `cap` 实现为冻结对象，卡与总纲写的是函数 `cap()`：同第 23 条的规则。结论：改设计文档对齐实现——`cap` 随模块导出为冻结的平台能力快照对象（`BuiltinPlatformCap`），不是函数；快照是纯数据，免去每次调用的分配，与第十节第 8 节第 7 条「注入不访问不绑定」一致。执行：index.md 第十节的 `cap()` 措辞由 0108 改写；1303 卡面第 36 行与 1306 验收里的 `cap()` 由本卡改写；`BuiltinCall` 的 "cap" 死分支随本卡第 13 条删除。
25. `ignoreMouse` 与 `shapeSet` 的关系：设计（第十节第 5 节第 6 条）只给一条路——透传用 `shapeSet(win, { accept_events: false })` 配 `forward_mouse`；实现有三条——独立函数 `ignoreMouse(ignore, forward, win?)`、open 的开关、shapeSet 的开关（kShapeKeyLi 同时含 accept_events 与 forward_mouse）。结论：改实现对齐设计——`ignoreMouse` 从模块撤下（builtin.cc 的 kWindowExportLi 与 plugin_context.cc 的分支删除），透传统一走 open/shapeSet 的 accept_events 与 forward_mouse；ABI 的 window_ignore_mouse 表项与 WEB0_PL_WINCAP_IGNORE_MOUSE 位按 1302 的版本化规则处理（位保留、表项标注内置模块不再使用，是否随版本化清理与 1302 一起定）。理由：同一开关三条写法会分叉状态（shapeSet 设过 accept_events 再调 ignoreMouse 谁赢没有答案）；设计已选 shapeSet 一条；独立函数没有 shapeSet 给不了的东西。
26. 托盘保活来源缺 ABI 入口：index.md 第十节第 6 节把托盘图标定为保活来源，托盘却无法通知客户端「有图标在场」。结论：建议按 1302 建立的 ABI 版本化规则追加宿主表入口（按上下文记账、上下文关闭自动释放），托盘在 icon_new/icon_rm/sweep 时调用；这是 ABI 追加，属用户拍板事项（本卡建议加），拍板后拆新卡实现，本卡不动 ABI。
27. app:// 的边界四项：
   (a) 网页窗口与跨源 iframe 能否加载 app://localhost。现状：网页窗口（kWeb）的主 frame 导航到 app://localhost 放行——security.cc 的导航 throttle 对非 kApp 窗口一律 PROCEED，主 frame 的 app:// 工厂注册不带来源检查；跨源 iframe 的子资源与 frame 加载已被 browser_client.cc 的 `RegisterNonNetworkSubresourceURLLoaderFactories` 的 initiator 检查拦住（落地时补回归测试钉住）。结论：建议拦——网页窗口主 frame 加载 app:// 按离开应用来源处理（按 NAV 规则取消或外递），site_loader 的响应补 X-Frame-Options: SAMEORIGIN 作嵌框的第二道。依据：app://localhost 永远可信且带隐式 plugin:* 规则，网页窗口加载它等于把应用界面与可信来源交给任意网页（诱导交互、frame 来源变成 app://localhost 后模块导入按可信放行），与「远程内容进不了特权形态」「判定看 frame 自己的来源」的设计意图冲突。这是安全姿态收紧，属用户拍板事项；确认前本卡不动 security.cc 与 browser_client.cc 的这一处，确认后同步总纲第十节第 7 节。
   (b) 网页窗口传相对路径被静默补成 `app://localhost/...`（window_create.cc 的 `AppPageUrl`）。结论：改实现对齐设计精神——网页窗口的 url 必须是绝对地址，相对路径报 ERR_ARG 并说明；AppPageUrl 的静默补全只留给应用窗口与 config 的 start_script。理由：静默补全把写错的路径变成加载应用自身来源，与 (a) 叠加即必拒；早失败指向调用行更好。1303 卡面写明「网页窗口的 url 必须绝对」。
   (c) `frameless` 与 `decorated` 以矛盾值同时写出时静默后胜（window_create.cc 的 `ShapeOf`，注释自述 decorated 后写后胜）。结论：改实现对齐设计——1303 明确「互相冲突的组合在创建时拒绝」，两拼法同写（open 的 opts、set 与 shapeSet 的对象）报参数错误；单一拼法与预设组合维持「预设基线 + 显式覆写」。理由：报错只覆盖这一对拼法，不需要预设乘开关的冲突矩阵；后胜的次序语义不可文档化为可依赖行为。
   (d) `generation` 恒为 1（window.h 的 `generation_`、window_mgr.cc 的 `CloseDecided`/`Drop` 比较），它是 ABI 的一部分（WindowHandle.generation）。结论：保留 ABI 字段、文档写明恒为 1——window id 单调分配不复用，代次无信息；删除是 1302 的破坏性 ABI 变更，收益为零。`CloseDecided`/`Drop` 里的 generation 比较保留作防御。1302 卡面的 WindowHandle.generation 语义补一句「恒 1，为未来 id 复用保留」（本卡执行）。

## 三、测试

- 托盘：ivar 改 Weak 后「GC 掉 Tray 不 rm，清扫在限期内摘除图标与定时器」的用例；icon_new 失败时 create 报错；drop_icon 两地址分别判空；`cargo check -p web0_plugin_tray` 至少一个非 macOS 目标通过（第 2、3 条的回归）。
- 宿主测试（`plugin_host_test.cc`）：BuiltinCall 的 getter 抛异常后整条调用即停、页面拿到原异常（第 8 条）；kEventKindCount 改派生后掩码校验不变（第 11 条）；SetUi(nullptr) 的 ui_post 块在承诺线程 drop 恰好一次（第 12 条）。
- 窗口：尺寸钳制抽公共后的边界用例（0、负、超屏）；CapOfName 表驱动后现有能力用例全绿；SiteUrl 合一后 `app://` 的目录页行为不变；网页窗口相对路径报错（第 27 条 (b)）；frameless 与 decorated 同写报错（第 27 条 (c)）。
- `cargo test -p web0_plugin_tray`、`./test.sh`、`./sh/clippy.sh` 全绿。

## 四、相对参考路径

- ./engine/src/v8/src/execution/execution.cc
- ./engine/src/v8/src/api/api.cc
- ./issue/done/13_window_tray_host/1302_host_service_abi.md
- ./issue/index.md

## 五、验收标准与执行命令

- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过，宿主测试全绿。
- `cargo test -p web0_plugin_tray` 全绿；非 macOS 目标 `cargo check -p web0_plugin_tray` 通过。
- `./test.sh` 与 `./sh/clippy.sh` 通过。
- 设计待定五条（第 23-27 条）的结论已写在本卡；落地时按各条「执行」句落文字与代码，`bun tool/issuePlanCheck.js` 与 `bun tool/issueRefCheck.js` 0 错误（1302/1303/1306 卡面改动后引用仍可解析）。
- 第 26、27 条 (a) 属用户拍板事项：拍板前不改 ABI、不收紧安全姿态，落地记录里写明「待拍板」。

### 甄别记录

- 正确性 9 条全部核实成立：托盘 ivar（`#[ivars = Arc<Core>]`）、stub.rs 的 `crate::state`（lib.rs 只有 model 模块）、Cargo.toml 未门控、`ui_off` 的运行时 var_os、icon_rm 的 as_ptr 身份、drop_icon 的半泄漏、create 的无条件 Ok、set 分支的 side lambda（Get 失败返回 true 继续链）、icon_set 注释与两次拷贝。
- 改判：
  - 第 12 条（SetUi）：改判为「差一半」——订阅回调已按 runner 投回（SetUi 尾部 drop_li 循环），只剩 ui_post 块仍在 UI 线程 drop；条目按剩余缺口改写。
  - 第 16 条（CapOfName）：window_mgr.cc 一侧已从 optional 写法简化为 value_or 的 `CapOf`，两处写法分叉，仍表驱动合一。
  - 第 13 条死代码新增一处：`BuiltinCall` 的 "cap" 分支不可达（cap 以值绑定），随第 24 条的结论一并删。
- 设计待定：原 23-26 四条改写为 23-27 五条（拆出 ignoreMouse 与 shapeSet 的关系单独成条），每条写死结论与理由；结论执行的文字面拆给 0108（index.md 第十节）与本卡（1302/1303/1306 卡面），目标文件相应加了三张卡面文件。
- 与 0311 的交接：plugin_context.cc 由 0311 先改（绑定点已传 kThrow；v8_util.h 与 RunEntry 阶梯归本卡迁移）；本卡改 BuiltinCall 时不要动 0311 的绑定点与 fast 相关代码，迁移统一走 0311 建好的头。
- 与 0209 的交接：config.cc 由 0209 先改（TakeSwitch），本卡只动尺寸钳制与 SiteUrl 合并。
- 未核实：第 10 条托盘规范项的后四小项（共享 sweep 定时器、CoreState 显式清理、主线程断言、tests 重复断言）为审查子代理结论，落地时按符号复核。
