# 1307 窗口、托盘与宿主服务的审查修订

目标包: embed, web0_plugin_tray
目标文件: ./crate/builtin/tray/Cargo.toml, ./crate/builtin/tray/src/lib.rs, ./crate/builtin/tray/src/mac.rs, ./crate/builtin/tray/src/model.rs, ./crate/builtin/tray/src/stub.rs, ./crate/builtin/tray/tests/tray.rs, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_env.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/builtin.cc, ./embed/plugin/builtin.h, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc, ./embed/client/window_create.cc, ./embed/client/window_create.h, ./embed/client/host/runtime.cc, ./embed/client/host_service_ui.cc, ./embed/client/browser_client.cc, ./embed/client/security.cc, ./embed/client/browser_main_parts.cc, ./embed/client/cap.h, ./embed/client/cap.cc, ./embed/client/config.cc, ./embed/client/config.h, ./embed/platform/native_window.h, ./embed/platform/mac/window_mac.mm, ./embed/plugin/plugin_host_test.cc, ./issue/done/13_window_tray_host/1303_plugin_window.md, ./issue/done/13_window_tray_host/1302_host_service_abi.md, ./issue/ing/13_window_tray_host/1306_demo_pet.md
前置依赖: 1303, 1304, 1305, 0209, 0311

## 一、闭环目标

两个审查会话对 1303/1304/1305（窗口、形态、托盘）与宿主服务、托盘插件的全部意见在本卡收口：托盘 crate 的两个必然故障（ivar 强引用自持、非 macOS 编译失败）与一批资源管理缺陷修掉，BuiltinCall 带异常进 JS 的路径堵住；宿主服务的 `kEventKindCount` 与 `SetUi` 的 `ui_post` drop 线程已移交 1610（其第 14、12 条），本卡不再重复；随后把窗口侧的形状区间、逐边写入、关闭竞态、父窗口权利、死 API 与规范细节一次清掉（第 28-43 条）。`config.cc` 与 0209 交叠（0209 的开关解析在前，本卡只做钳制常量与 SiteUrl 的合并）；`plugin_context.cc` 与 0311 交叠（0311 在前，本卡以其建好的 v8_util.h 与已改的绑定点为起点）；`runtime.cc` 与 1610 交叠（1610 在前，本卡的 `set`/`boundsSet`/`title` 解析以它改完的 `send`/`on`/`off` 为起点，互不碰对方的分支）；公共头 v8_util.h/process_id.h 由 0311 建立，本卡只迁移自己文件里的份。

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
8. BuiltinCall 的 set 分支带着挂起异常继续进 JS：`embed/plugin/plugin_context.cc` 的 `BuiltinCall`。set 分支的 `side` lambda 在 `changes->Get` 失败（页面 getter 抛异常）时返回 true 当作「键缺席」，`||` 链继续对后面的 key 调 Get；其后的 title 读取同样带异常继续。`Invoke` 开头是 `DCHECK(!has_exception())`，debug 构建里后面的 key 若是会进 JS 的属性就命中断言，release 下门在 `StartBuiltinCall` 前拦住、行为正确但过程错误。主脚本侧 `embed/client/host/runtime.cc` 的 `"set"` 分支同款（side 的 Get 失败当成缺席、title 的 Get 失败也继续）。改法：side 失败时让整条链停下（OpenOptionsOf 与 boundsSet 的 number 已是失败即停，对齐）；两处都先 `HasPendingException` 再决定是否抛自己的 TypeError。这一处与 0311 同文件不同函数：0311 在前且不动 BuiltinCall，本卡以其落好的 v8_util.h 为起点改这里。
9. 托盘图标字节的注释与实际不符：`lib.rs` 的 `icon_set` 注释称字节 stay pinned without a copy，实际 `pixels_of` 在 JS 线程先拷成 `Box<[u8]>`、UI 线程再拷进 NSBitmapImageRep，共两次。改注释与口径；根治（PinnedBuf 跨线程送 run_on_ui）归 0311 的 SDK 缺口登记（其第 31 条 (c)）。1305 卡面的「只做一次拷贝」由 0108 更正（本卡只改代码注释，0108 在前）。

可延后（清理与规范，先修正确性）：

10. 托盘规范项：model.rs 与 mac.rs 的三把锁换 parking_lot（mac.rs 的 ICON_LI、model.rs 的 state 与菜单锁）；`rows_of`/`pixels_of`/`opts_of` 英文复数命名改 `_li` 或单数；每图标一个 4Hz 定时器改共享一个全局 sweep 定时器；sweep 的 drop_icon 不清 CoreState.item 与 target、依赖隐含次序，改显式清理；sweep 定时器里的 AppKit 调用不经 run_on_ui、隐含「宿主 UI 线程即主线程」，加显式主线程断言或改投递；`desc_of` 测试专用入口以 pub 加 expect 进 rlib 公开 API，收窄；tests/tray.rs 的重复断言删一条。（后四项为审查子代理结论，落地时按符号逐个复核。）
11. （移交 1610 第 14 条）kEventKindCount 两份与「one task of a kind」注释：`host_service.h` 与 `host_service.cc` 各一份，改事件表时要同步两处。1610 收口为一份从 WEB0_PL_EVENT_ALL 派生的常量，并改注释为「每通道至多一条」。本卡不再改。
12. （移交 1610 第 12 条）SetUi(nullptr) 的 drop 线程承诺：订阅回调已按上下文 runner 投回（`SetUi` 尾部 `drop_li` 循环，无 runner 才就地 drop），但从未运行的 `ui_post` 块仍在 UI 线程 drop，与 `web0_plugin.h` 的承诺不符。1610 把 queued `UiCall` 的 drop 投回上下文 runner，并把 `DeliverCloseEvent` 与 `CheckSubscription` 的锁外裸指针一并收口。本卡不再改。
13. 死代码：`host_service_ui.cc` 的 RunWindowOp 里 switch 的 kCreate case 不可达（kCreate 在前面已答，注释 "Answered above"）、`ActionOf` 末尾的 return 不可达；`plugin_context.cc` 的 `ForgetBuiltinEvent` 里 `!isolate_` 不可达（注释自述 drop 跑在 isolate 存活的序列上）；`BuiltinCall` 的 "cap" 分支不可达——cap 在模块绑定时以冻结对象为值（`BuiltinPlatformCap`），从不绑成函数。删。
14. host_service.cc 三段逐字雷同：`StartOp`、`PostUiTask`、`Subscribe` 都是查上下文、查 ui_、查 runner、填 HostCaller、AddCallLocked、投递失败回滚。抽 `BeginLocked` 与 `PostCallLocked`。
15. 窗口尺寸钳制多处合一，且 min/max 没有区间校验：window_mgr.cc 的 `std::clamp`（kWindowMinWidth/kWindowMaxWidth）、window.cc 的两处（SetContentsBounds 一带与 boundsSet 一路）、config.cc 的一处，抽到 `embed/platform/native_window.h` 的常量旁。现状还有三个缺陷（P1-1、P2-5）：(a) `window_create.cc` 的 `CreateWindowChecked`（约 173-186 行）直接采纳 `ask.min_size`/`ask.max_size`，`std::clamp(v, min, max)` 在 `min > 16384` 时违反 `lo <= hi`，mac 的 `contentMinSize > contentMaxSize` 也没有意义；(b) `Window::max_size_`（window.cc 约 196 行）只在构造时存下，运行期只钳 `min_size_`，`boundsSet`/页面 resize 可超 max，`ask.max_size` 也能越过 16384 的平台上限；(c) `ask.size` 创建时不钳到 max。改法：在 `native_window.h` 加纯函数 `gfx::Size ClampWindowSize(const gfx::Size& size, const gfx::Size& min, const gfx::Size& max)`：先把 min 每边钳到 `[0, kWindowMax]`，max 为 0 的边取 `kWindowMax`，否则钳到 `[min, kWindowMax]`，再钳 size；三处调用（创建、`FlushBounds`、`Window::SetContentsBounds`）共用，`window.h` 加 `max_size()` getter（与 `min_size()` 并列），`FlushBounds` 用它而不是只读 min。`window_create.h` 的注释写明「max 为 0 的边就是平台上限」。config.cc 与 0209 交叠：0209 在前且只动开关解析，本卡落地时以其改完的文件为起点。测试：第 43 条的 `min>max`、`min>16384`、0、负值边界用例。
16. CapOfName 多处表驱动，且词表外返回 0 会 fail-open：window_mgr.cc 的 `CapOf`（五处 `static const CapSet`，`value_or(kNoCap)` 写法）与 window.cc 的三处（optional 写法）；两处写法已分叉，词表封闭，改表驱动合一。`embed/client/cap.h` 的 `CapNames` 改名 `CapNameLi`。同一处的正确性缺陷（P3-13）：`CapOf` 的 `CapOfName("win:write").value_or(kNoCap)` 在名字从 Rust 词表消失时得到 0，而 `HasCap(set, 0)` 恒真，`Allow` 就放行。改法：`CapOf` 保留 `std::optional<CapSet>`，`Allow` 在 `!need` 时拒绝并记一条 ERROR（词表是编译期封闭集合，正常永不发生，不许静默 fail-open）。测试：`plugin_host_test.cc` 已断言 `win:read/win:create` 的位；新增「词表里没有的名字让 `Allow` 拒绝」需要可注入的名字，若不值得加接口，至少把 `CapOfName` 的既有断言覆盖到 `Allow` 的全部五个 action。
17. 窗口操作的三重校验（应用窗口、能力位、主 frame、受信来源）三处：window.cc 三处 `static const std::optional<CapSet>` 所在的操作入口，合一。
18. window_mgr.cc 的重复块：两连发 `insert_or_assign` 加 `GrantPublish`（约 553-567 行一带）与 NativeWindowEvent 到 WindowEventKind 的 switch，收拢。
19. config.cc 的 `SiteUrl` 与 `window_create.cc` 的 `AppPageUrl` 是同一件事（app 根 URL 的拼装），合一。与第 27 条 (b) 联动：合一后的函数只服务应用窗口与 start_script，网页窗口的相对路径走报错（见第 27 条）。
20. 迁移公共头（本卡侧）：`plugin_context.cc` 的 `StringOf` 与状态码到异常阶梯的 RunEntry 侧迁到 embed/plugin/v8_util.h；`host_service.cc` 的进程内 id 计数器迁到 embed/plugin/process_id.h（两份头由 0311 建立，0311 在前）。
21. 注释与实现不符三处：window.cc 的 SetContentsBounds 只钳尺寸不管出屏；native_window.h 的 ZoomAsked 只看符号；browser_main_parts.cc 的 WindowClosed 实际在管理器释放窗口之后才调（注释称之前）。改正注释。
22. 其余规范：host_service.cc 的 16 毫秒提常量；window_mgr.h 整头包含 window.h 改前置声明；window_mac.mm 的 `Show` 与 `Focus` 逐字相同（约 344、401 行），合一；host_service_ui.cc 的 `ToHostState` 上方那句「The capabilities of the platform...」是错位注释（它属于 `ShowOf` 一带），移到它该在的位置或删（P3-20）。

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

### 第三轮审查：窗口层补遗（第 28-43 条）

28. `set` 的逐边语义：`embed/client/host/runtime.cc` 的 `"set"` 分支（约 404-421 行）与 `embed/plugin/plugin_context.cc` 的 `"set"` 分支（约 1767-1783 行）在任意一边出现时把 `bounds_have` 置真，未写的边留在 0；`embed/client/host_service_ui.cc` 的 `kSet`（约 517-540 行）把整个 `HostRect` 交给 `SetBounds`，`FlushBounds` 只钳宽高，于是 `set(win, {width: 800})` 把窗口挪到 (0,0) 并缩到最小。改法：`host_service.h` 的 `WindowOp::bounds_have` 从 bool 改成逐边掩码（`kEdgeX | kEdgeY | kEdgeWidth | kEdgeHeight`，四个常量与 `kEdgeAll` 定义在 `WindowOp` 旁），三个生产者都填：`runtime.cc` 与 `plugin_context.cc` 按实际写出的键置位，`plugin_env.cc` 的 `WindowSet` 收到整矩形就置 `kEdgeAll`（否则 ABI 的 set 只改 x 一个方向）；`host_service_ui.cc` 在 `SetBounds` 前用 `manager_->StateOf(target).bounds` 补齐未写的边，再走队列；`plugin_host_test.cc` 的 `op.bounds_have = true` 与 `EXPECT_TRUE` 改 `kEdgeAll`。测试：`set(win, {width: 800})` 只改宽、位置与高不变；`set(win, {x: 10})` 只改 x；`set(win, {x: 1, y: 2, width: 3, height: 4})` 与整矩形等价。

29. `boundsSet` 的逐字段校验无效：同一函数里的 `boundsSet` 分支（runtime.cc 约 465-486 行、plugin_context.cc 约 1850-1880 行一带）对四个键都调 `Int32Value`；`undefined` 经 `ToNumber` 得 NaN、`ToInt32` 得 0，返回成功，于是 `boundsSet({width, height})` 把窗口移到 (0,0)。`set` 的已写边也接受字符串/NaN。改法：抽 `bool NumberField(v8::Local<v8::Context>, v8::Local<v8::Value>, int32_t*)`：`IsNumber`、`std::isfinite`、整数值、int32 范围内才成功；`boundsSet` 四个键缺一即 TypeError，`set` 只校验写出的边。测试：`boundsSet({width: 800, height: 600})`、`boundsSet({x: '1', ...})`、`boundsSet({x: NaN, ...})` 都是 TypeError 且不发 UI 任务；完整矩形成功。

30. 关闭中的窗口还能被操作：`window.cc` 的 `Show`/`Hide`/`SetShape`/`SetTitle`/`Focus`/`Minimize`/`Maximize`/`Restore`/`SetIgnoreMouse`/`StartDrag`（约 259-375 行）都不看 `is_closing()`；`WindowManager` 的对应薄方法（约 337-486 行）也不看，`host_service_ui.cc` 的 `RunWindowOp` 在 `Find(target)` 后直接调用。窗口从 `Close()` 到 `Drop` 之间是「关闭中」，对已关闭的 NSWindow 再上屏会出幽灵窗口。改法：`HostServiceUi::RunWindowOp` 在 `Find` 后加 `if (window->is_closing()) → ERR_NO_WINDOW`；`WindowManager::Allow` 对调用者自己的窗口也用 `is_closing()` 拒绝；薄方法统一经一个 `FindLive(id)`（`Find` + `is_closing`）取窗口。测试：订阅 close、`close()` 之后同一轮再 `show`/`move`/`bounds`：都是 NoWindow，原生层没有调用。

31. `parent` 只看存在、不看权利：`window_mgr.cc` 的 `Create`（约 147-153 行）只查 `Find(opt.parent)` 非空；持有 `win:create` 的页面可以把窗口挂到任意应用窗口之上（伪装、跟随移动），甚至把网页窗口挂上去。`web` 窗口的 parent 也没有被拒。改法：在 `host_service_ui.cc` 的 `Create`（知道调用者身份）里统一裁决：`ask.trust == kWeb && op.parent != 0` → NOT_ALLOWED；非 host 调用者把窗口挂到别的窗口（`op.parent != who.window_id`）时，要求调用者自己的窗口持有 `win:others`——用 `manager_->Allow(who, WindowAction::kOthers, who.window_id)` 查（`target == caller.window_id` 的分支只查调用者自己的能力，不会去要求父窗口也持有 `win:others`），再确认 `manager_->Find(op.parent)` 存在；host 不受限。主脚本的 `open` 走 `BrowserMainParts::OpenWindowOnUi`，`caller_is_host` 为真，保持放行。测试：页面无 `win:others` 把新窗口挂到另一个应用窗口 → NOT_ALLOWED；有 `win:others` → 允许；`trust: WEB` 带 parent → NOT_ALLOWED。

32. `is_fullscreen_` 不从 `opt.fullscreen` 初始化：`window.h` 的 `is_fullscreen_`（约 309 行）默认 false，`window_mac.mm` 的构造在 `opt.fullscreen` 时用 `performSelector:afterDelay:0` 进入全屏；随后 `shapeSet(win, {fullscreen: false})` 走 `Window::SetFullscreen(false)`，`is_fullscreen_ == false` 直接返回，窗口永远全屏。改法：构造函数初始化 `is_fullscreen_(opt.fullscreen)`；`WindowMac` 把首次延迟 toggle 记为 pending，`SetFullscreen(false)` 在 pending 期间取消它（或在 `makeKeyAndOrderFront` 后同步进入，让状态与 flag 一致）。测试：`open({fullscreen: true})` 后立刻 `shapeSet({fullscreen: false})`：窗口不在全屏；不调 shapeSet 的窗口在全屏。

33. 半透明背景被页面白底盖住，运行期关透明又丢背景：`window.cc` 的构造函数（约 197-201 行）只在 `opt.transparent` 时 `SetPageBaseBackgroundColor(SK_ColorTRANSPARENT)`；`background` 的 alpha < 255 时原生窗口透明，页面基底仍是白的，半透明看不到。`SetShape` 关透明时（约 282-286 行）把页面基底清成 `nullopt`、`WindowMac::SetTransparent(false)` 又把原生背景设成系统色，ask 写的背景丢失（P3-12）。改法：`Window` 保存 `background_have_`/`background_`；构造与 `SetShape` 用一个 `ApplyBackground()`：`opt.transparent` 或（`background_have_` 且 alpha < 255）→ 页面基底透明；否则 `nullopt`。关透明时原生回到 `background_` 的颜色而不是系统色。测试：`open({background: 0x00000080})` 的页面基底是透明；`shapeSet({transparent: true})` 再 `shapeSet({transparent: false})` 后背景仍是 ask 的颜色。

34. 死 API：`WindowManager::SetMinMaxSize`（window_mgr.cc 约 468-478 行）、`Window::SetMinMaxSize`（window.cc 约 318-320 行）、`NativeWindow::SetMinMaxSize` 与 mac 实现都没有调用者；`SetMinMaxSize` 还不同步 `min_size_`/`max_size_`。`SetBackgroundColor` 的整条链只剩 `WindowManager::SetBackgroundColor`（约 480-488 行）没有调用者，但 `Window::SetBackgroundColor` 与 `NativeWindow::SetBackgroundColor` 是第 33 条 `ApplyBackground()` 恢复 ask 背景要用的原语，保留。改法：删 `SetMinMaxSize` 的整条链与 `WindowManager::SetBackgroundColor`；`Window::SetBackgroundColor`/`NativeWindow::SetBackgroundColor` 保留并只由 `ApplyBackground()` 调用。测试：构建与 `grep` 无调用者（`SetBackgroundColor` 只出现在 `ApplyBackground`）。

35. 系统关闭路径不置 `closing_`：`window.cc` 的 `Window::CloseAsk`（约 836-841 行）只问 `manager_->RequestClose`；用户点关闭盒时 NSWindow 自己关闭，`Window::WindowClosed`（约 843-847 行）只通知管理器，`closing_` 直到 `Window::Close()` 才置真。原生窗口已关、`Drop` 还没跑的窗口仍被当成开着（P3-10）。改法：`Window::WindowClosed` 先 `closing_ = true` 再 `manager_->OnWindowClosed(this)`。测试：原生关闭（模拟 `WindowClosed`）后同一轮的操作都是 NoWindow。

36. `window_mac` 析构漏清 `onCloseAsk`：`window_mac.mm` 的 `~WindowMac`（约 320-329 行）清了 `onClose`/`onLeaveFullscreen`/`onZoom`/`onEvent`，唯独没清 `onCloseAsk`；NSWindow 被外部保活（父窗口的 child、或 `releasedWhenClosed = NO`）时 block 仍持有已析构的 `this`，下次关闭问询是 UAF（P3-11）。改法：析构里 `window_.onCloseAsk = nil;`。测试：不可单测，代码审查 + 父/子窗口同轮销毁的手工用例。

37. `boundsSet` 在不能移动的平台上仍改原点：`host_service_ui.cc` 的 `kBoundsSet`（约 546-582 行）只对 `kMove` 查 `capabilities().move`；`kBoundsSet` 直接 `SetBounds`，Wayland 这类没有 `move` 的平台会被绕过。改法：`WindowManager::SetBounds` 在 `!capabilities_.move` 时保留当前原点（只应用宽高）；要改原点的调用在 `HostServiceUi` 就拒绝（ERR_UNSUPPORTED），两种行为选一，卡里选「保留原点」——`boundsSet` 的语义仍是设定的矩形，落点由平台决定，答复里带落地 bounds。测试：平台能力 `move=false` 的单元用例（`WindowManager` 需可注入能力表，若成本高则代码审查并记入落地记录）。

38. `ShapeFor` 的名字与行为：`window_mgr.cc` 的 `ShapeFor`（约 87-107 行）对 web 窗口把 frameless/fullscreen/transparent/on_top/skip_taskbar/accept_events/forward_mouse/resizable 静默重置，名字却像 `window_create.cc` 的 `ShapeOf`（按 shape 位生成选项），注释说的是「nothing it loads may make it...」——实际是创建时强制 web 窗口为普通形态，不是「加载内容之后」。`Adopt`（页面 `window.open`）走它，重置是必要的（不能让 config 的形态漏给网页窗口），不能删。改法：改名 `OrdinaryShape`（或 `WebOrdinaryShape`），注释改成「web 窗口在创建时就是普通窗口；页面与 config 的形态都不生效」；`Create` 一侧已在 `CreateWindowChecked` 拒过特权形态，保留作为 `Adopt` 的唯一守卫。测试：现有网页窗口用例全绿。

39. `SendMessage` 不检查 `msg:host`、拼接不 reserve：`host_service_ui.cc` 的 `SendMessage`（约 269-306 行）只查 frame 活着，然后执行 `__web0Msg(...)`；窗口没有 `msg:host` 时 `PluginContext::Install` 根本没定义这个全局，`ExecuteJavaScript` 的 ReferenceError 被吞。改法：`if ((window->cap() & kCapMsgHost) == 0) { log; return; }`；`script.reserve(...)` 按 channel + base64 长度预估。测试：主脚本向没有 `msg:host` 的窗口 `send`：没有 JS 执行、日志有原因；有 `msg:host` 的窗口照常收到。

40. `set({title: ''})` 清不掉标题：`host_service_ui.cc` 的 `kSet` 用 `if (!op.title.empty())` 判断写不写标题，空串被当成「没写」；`title(win, '')` 却能清。改法：`WindowOp` 加 `bool title_have`，三个生产者按键是否存在置位（`plugin_env.cc` 的 `WindowSet` 收到非空 `title->data` 即置位），`kSet` 改判 `title_have`。测试：`set(win, {title: ''})` 后 `title(win)` 是空串；`set(win, {})` 不改标题。

41. 写合并与事件派发的三个小开销：`window_mgr.cc` 的 `FlushMove`/`FlushBounds`（约 291-335 行）成功路径不删条目（这是有意的，让下一笔写入复用同一个 `WindowWrite`，不立改）；但 `FlushBounds` 在 `waiters` 为空时仍调 `window->content_bounds()` 做原生回读，`FlushMove` 同样；`OnWindowEvent`/`OnWindowKind`（约 675-712 行）用 `Find(window->id())` 判活后 `StateOf(window->id())` 又 `Find` 一次。改法：`waiters.empty()` 时跳过回读（`Answer` 本来就不需要 bounds）；`Find` 一次，用窗口指针算 `WindowState`（把 `StateOf` 的窗口字段读取抽 `StateOfWindow(const Window&)`）。测试：现有 `WindowWrite` 用例与事件用例全绿。

42. `skip_taskbar` 的运行期开关没有实现：1303 卡第 34 行把 `skip_taskbar` 列为 `shapeSet` 的运行期开关，但 ABI 的形状位（`WEB0_PL_SHAPE_*`）没有它，`kShapeKeyLi`（plugin_context.cc 约 592-605 行）也没有，`SetShape` 不处理；它只在 `open` 的 options 与 TOOL/PET 预设里生效。改法：改设计文档对齐实现——1303 卡第 34 行删掉 `skip_taskbar`，第 23 行保留（open 的开关）；`builtin.h` 的 `kShapeKeyLi` 旁加一句「skip_taskbar 不是运行期形状位」。不新增 ABI 位（mac 上是进程级 activation policy，运行期改一个窗口等于改全应用）。`BuiltinShapeOf` 只遍历键表，`shapeSet({skip_taskbar: true})` 的该键被忽略；改完文档后它不是承诺过的开关。测试：文档改动，无代码行为变化。

43. AppPageUrl 与尺寸钳制没有单测：`window_create.cc` 的 `AppPageUrl`（约 69-109 行）对 query/fragment（`?`、`#`、`?q#f`、空 query）与 `app://localhost/` 基线没有用例；第 15 条的 `ClampWindowSize` 的 `min>max`、`min>16384`、0、负值也没有。改法：第 19 条已把 `AppPageUrl` 与 `config.cc` 的 `SiteUrl` 合一，合一后的函数放在 `config.h`/`config.cc`（只依赖 GURL），在 0209 建立的 client 单测目标里加纯函数用例（该目标随 0209 落地，本卡不新开 GN 目标）；`ClampWindowSize` 是 `native_window.h` 的 inline 纯函数，同一测试目标覆盖。测试：`app://localhost/` 基线、`/a?x=1`、`/a#f`、`/a?x=1#f`、`?` 空 query、`#` 空 fragment；`min>max`、`min>16384`、`max=0`、负 min。

## 三、测试

- 托盘：ivar 改 Weak 后「GC 掉 Tray 不 rm，清扫在限期内摘除图标与定时器」的用例；icon_new 失败时 create 报错；drop_icon 两地址分别判空；`cargo check -p web0_plugin_tray` 至少一个非 macOS 目标通过（第 2、3 条的回归）。
- 宿主测试（`plugin_host_test.cc`）：BuiltinCall 与主脚本 `set` 的 getter 抛异常后整条调用即停、页面拿到原异常（第 8 条）；`ASetCarriesItsBoundsItsTitleAndItsShape` 改逐边掩码后位置/宽高/空标题各一组（第 28、40 条）；`boundsSet` 缺字段/字符串/NaN 的 TypeError（第 29 条）；关闭中窗口的 show/move/bounds 都是 NoWindow（第 30、35 条）；`SendToPage` 在 `msg:host` 缺失时不执行脚本、在途上限（第 39 条、1610 第 7 条）。
- 窗口与端到端：尺寸钳制抽公共后的边界用例（`min>max`、`min>16384`、`max=0`、0、负值）与 `AppPageUrl` 的 query/fragment 组合（第 15、43 条）；CapOfName 表驱动后现有能力用例全绿（第 16 条）；SiteUrl 合一后 `app://` 的目录页行为不变；网页窗口相对路径报错（第 27 条 (b)）；frameless 与 decorated 同写报错（第 27 条 (c)）；parent 权利、web 窗口带 parent、全屏初始化/早关、半透明基底与背景恢复（第 31-33 条）走 `--test` 端到端（`HostServiceUi` 没有无 `//content` 的单测目标）。
- `WindowWrite` 与事件派发的现有用例全绿（第 41 条）；`grep` 确认 `SetMinMaxSize` 整条链与 `WindowManager::SetBackgroundColor` 已删、`SetBackgroundColor` 只由 `ApplyBackground` 调用（第 34 条）。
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
  - 第 12 条（SetUi）：整条移交 1610（其第 12 条）。订阅回调的投回已落，`ui_post` 块的 drop 线程与 `DeliverCloseEvent`/`CheckSubscription` 的裸指针一并由 1610 收口；本卡只留指针，不再重复。
  - 第 16 条（CapOfName）：window_mgr.cc 一侧已从 optional 写法简化为 value_or 的 `CapOf`，两处写法分叉，仍表驱动合一；同条补上 P3-13 的 `HasCap(set, 0)` fail-open。
  - 第 13 条死代码新增一处：`BuiltinCall` 的 "cap" 分支不可达（cap 以值绑定），随第 24 条的结论一并删。
- 设计待定：原 23-26 四条改写为 23-27 五条（拆出 ignoreMouse 与 shapeSet 的关系单独成条），每条写死结论与理由；结论执行的文字面拆给 0108（index.md 第十节）与本卡（1302/1303/1306 卡面），目标文件相应加了三张卡面文件。
- 第三轮审查（window.md）：
  - 收：P1-1 与 P2-5 并入第 15 条（同一处钳制，补 min/max 区间与 max_size）；P2-2 → 第 28 条；P2-9 → 第 29 条；P2-3 → 第 30 条；P2-4 → 第 31 条；P2-6 → 第 32 条；P2-7 与 P3-12 → 第 33 条；P3-10 → 第 35 条；P3-11 → 第 36 条；P3-13 → 第 16 条；P3-14 → 第 37 条；P3-15 → 第 38 条；P3-16 → 第 34 条；P3-20 → 第 22 条（错位注释）；P3-21 → 第 39 条；P3-22 → 第 40 条；P3-23 → 第 41 条；P3-25 → 第 42 条；P3-28 → 第 43 条。
  - 移交：原第 11 条（kEventKindCount 两份）→ 1610 第 14 条；原第 12 条（SetUi 的 ui_post drop）→ 1610 第 12 条。
  - 删（不成立/不值得/别的卡）：
    - P3-17（max 0 保留默认）：`opt.max_size = ask.max_size` 的 0 与负值在 mac 层都被 `> 0` 判成「无上限」，行为本就等于默认；第 15 条归一化后更明确，不单独立条。
    - P3-18（StartDrag 无条件 true）：mac 的 `WindowCapabilities.drag = false`（window_mac.mm:537），唯一 no-op 的原生实现在能力位为假时根本走不到，判不成立。
    - P3-19（SetContentsBounds 注释称不能送出屏幕）：已由既有第 21 条覆盖（改注释），不重复。
    - P3-24（ScreenTop 缓存）：每次调用取 `[NSScreen screens].firstObject` 属实，但拖拽一帧只有 2-3 次；缓存要挂屏幕参数变更通知才有正确性，收益与复杂度不成比例，判不值得。
    - P3-26（pet.js 细节）与 P3-27 的 1306 卡面漂移：属 1306 演示，另一代理负责，本卡不碰。
    - P2-8（app/pet 设置窗口演示坏）：属 1306 演示，同上。
- 与 0311 的交接：plugin_context.cc 由 0311 先改（绑定点已传 kThrow；v8_util.h 与 RunEntry 阶梯归本卡迁移）；本卡改 BuiltinCall 时不要动 0311 的绑定点与 fast 相关代码，迁移统一走 0311 建好的头。
- 与 0209 的交接：config.cc 由 0209 先改（TakeSwitch），本卡只动尺寸钳制与 SiteUrl 合并；第 43 条的单测落在 0209 建立的 client 单测目标里。
- 与 1610 的交接：`runtime.cc` 的 `send`/`on`/`off`/`onHostMsg` 由 1610 改；本卡的 `set`/`boundsSet`/`title` 解析（第 28、29、40 条）只在它改完后动同一函数的这两个分支，`WindowOp` 的逐边掩码与 `title_have` 由本卡定义。
- 未核实：第 10 条托盘规范项的后四小项（共享 sweep 定时器、CoreState 显式清理、主线程断言、tests 重复断言）为审查子代理结论，落地时按符号复核。
