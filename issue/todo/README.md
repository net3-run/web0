# web0 开发规划

本规划把仓库从旧方向（Tauri 运行时）的工作区骨架，推进到一个五平台单进程多线程的剪裁版浏览器客户端，加一套把 Rust 函数注入 V8 的插件 SDK。架构总纲、特性矩阵与五平台对照见 [../index.md](../index.md)。

## 路线

1. **工具台与重组（P01）**：工作区、校验工具、Chromium fork 子仓、`patch.js` 与特性生成器是按旧方向建起来的，0106 把工作区重组到新方向。
2. **macOS 客户端与插件 SDK（P02–P03）**：先在宿主机 macOS 上跑通客户端，即单进程、原生窗口、加载本地文件或网址；再交付插件 C ABI 与 Rust SDK，依次是纯 JS ESM 按需导入、`web0:` 懒绑定、同步直调与元组/驻留键、不透明 GC 句柄与 `v8::Private` 防环、零拷贝缓冲、异步与 `PinnedBuf`、自动快速调用、回调与跨线程通道，最后收尾跨平台构建、JSDoc 存根、`--watch` 热重建与三层测试台。
3. **分层裁剪（P04–P07）**：Tier A 原生 GN 裁剪与资源内嵌、V8 三档与 Graphite 加 Dawn、Tier B 特征补丁、Tier C 深水区。默认构建像 Chrome，每关一个特性，以行为与体积差验收。
4. **扩面、窗口、脚手架与收尾（P08–P14）**：Linux、Windows、Android 依次适配；iOS 以真机探针为闸门，无 JIT、去掉两个受授权保护的系统框架、插件做成 framework；P12 完成 Chrome 自动升级、基准台、客户端发布打包与文档收尾，并把差链路上的同步做法（按版本预取、分批取包）收进脚本；P13 交付内核窗口管理器、UI 线程宿主服务 ABI、以 ESM 导入的 `web0:window` 与 `web0:tray` 插件、跨平台无边框/透明/拖拽及电子宠物端到端演示；P14 交付基于 `clap_args` 与 `serde_nt` 的跨 5 端（10 架构）应用脚手架 CLI、SVG 智能裁剪与图标/产品图生成、`dylib`/`static`/`rebuild` 三模式引擎供给，以及 Docker + `cargo-zigbuild` 交叉编译模板。
5. **主脚本、内置模块与能力模型（P16）**：应用以主脚本为入口，它跑在自己的 isolate 与线程上，渲染器预热之后启动，由它创建初始窗口；创建窗口、切形态、拖拽这些函数以 `web0:window` 模块导入到白名单来源，页面不写配置就能用；每次调用带着宿主记下的调用者身份，按窗口被授予的能力放行或拒绝，窗口分应用窗口与网页窗口两类；启动流程、保活与退出顺序、性能规则与度量在这里收口。P13 的 `web0:window` 依赖它，两期交错推进。
6. **架构收口（P17）**：P16 之后把页面与主脚本两套内置绑定、两套窗口 ask、两套 loader 与消息通道、两套订阅/预算收成一份；状态码、形状、事件、能力、窗口种类各一张表，`WindowOp` 成为唯一 ask，Rust SDK 只留一套公共路径；不新增功能，只删重复与旧入口。
7. **性能、复杂度与架构深度重构（P18）**：对标 `deno_core` 与 `napi-rs` 全仓审查后，彻底删除 C ABI 向下兼容分支与防御式回退，18 个窗口入口收口为单一 `window_op`；合并 3 个微型嵌入 Rust crate 并统一工作区依赖；消除 Rust SDK 异步双重装箱、`Arc<HostWaker>` 与逐字符串堆分配；补齐 V8 Fast API 与纯标量零宿主查表快路径；全面扁平化 C++ 插件与客户端热路径容器并拆分 2000+ 行巨型单文件。
8. **启动脚本模块的 V8 Code Cache（P19）**：只为宿主 isolate 的 `app://localhost` ES 模块生成并复用 V8 code cache，按源内容哈希与构建键落盘到用户缓存目录；首次启动编译后写缓存，后续启动用 `CachedData` 反序列化，缓存失效、截断或版本不符时回退编译并重写。不动 `External`、模块引用表、页面/插件 isolate 与 ABI，以冷启动 P50/P99 与缓存命中率验收。
9. **产品架构演进与极致体验（P20）**：消除冷启动 5ms 轮询并引入主脚本 V8 Snapshot；`msg:host` 升级为进程内零拷贝 Structured Clone + `BackingStore` 转移；封死 `TRUST_WEB → app://` 导航升级并补齐宿主 `keepAlive` ABI；打通 `static` 模式静态插件注册表与单文件只读资产归档；利用单进程优势实现 `--dev` 亚 50ms 主脚本热重启；固化 Core Builtin 与 Official Plugins 边界并补齐 `web0:app` 路径/深链原语；全仓清零 `web0-cdp` 与 `sysinfo` 残留的 7 处定时轮询与盲睡；优化 `site_loader` 按需流式读取、macOS 拖拽 `setFrameOrigin:`、图标多核并行渲染与截图对比零解码短路。
10. **深层零轮询、单趟流式 I/O 与热路径清零（P21）**：彻底删除 macOS 托盘 250ms `NSTimer` 轮询改为 `Tray::drop` + GCD 主队列事件移除并清零 `pet` 心跳轮询；`ModuleLoader` 扁平化为 `absl::flat_hash_map` 并消除 `ResolveUrl` 双重 `GURL ↔ v8::String` 往返与 `Policy`/`PluginLoader` 重复堆字符串分配；`web0-engine` 打包与拉取升级为单趟流式校验与多核 Zstd/SHA-256；移除 `sysinfo` 采样器内部阻塞 `thread::sleep`、进程表改 $O(N)$ Top-K 选优，`icon/product` 改为交集矩形合成与 `std::thread::scope` 并行渲染。
11. **Fearless SIMD 数据并行加速（P22）**：在工作区统一引入零 `unsafe` 跨架构 `fearless_simd`，向量化 `web0_icon` 全链路像素管线（解预乘、圆角 SDF 抗锯齿、黑底/白底/Porter-Duff 合成、macOS 模板掩码、RGBA/BGRA/RGB 通道重排与 DIB AND 掩码），并加速 `web0_cdp` 4K 截图无分支比对标红与 `web0_plugin` `retain_latin1` ASCII 快路径。
12. **跨界热路径、窗口原生层与工具链深度清零（P23）**：`MemoryLoader` 小响应同步直写与 `HEAD` 零管道，macOS `WindowMac` 缓存主屏高度并消除 5 个 ObjC 堆 Block；`window_options` 全面驻留键与 `cap_li` 单趟位掩码解析；`web0_plugin` `Live` 原子直读、消除 `ChannelCall` 双重分配与 `Vec<T>` 64 槽位批量跨界；`patchPlan` 目录级并发 Git 调度与 `pluginBuild` 元数据缓存消除 `sourceTouch` 二次重编。
13. **并发通道去退化、SDK 借用零句柄与构建核验加速（P24）**：消除 `callback.cc` 突发消息 $O(N^2)$ 队列头部擦除与全局 `RetiredChannels` 线性扫描，分片扁平化 `ChannelRegistry`/`WakerRegistry` 与 `delivery.h` 三大投递表；消除 Rust SDK `&T`/`&mut T` 借用与 `Own<T>` 返回时的冗余 `v8::Global` 持久句柄分配（3 次 FFI 降至 1 次）及槽位扩容逐次 CSPRNG 调用；`BrowserClient` 缓存 UA 并按策略按需挂载 `PluginLoaderFactory`，`rebuild` 升级多核并行入库，`featureCheck` GN 参数扫描切原生多核 `rg`。
14. **热路径零分配、锁收敛与工具链单趟化（P25）**：客户端 `app://` 读路径的解析缓存、窗口调用 origin 校验去 URL 解析、site 请求管线中段直读与权限词表交叉校验；插件宿主 `host_service` 表扁平化与 O(1) 路由、builtin 桥驻留键与枚举分派、上下文身份串缓存与 dispatch 栈槽位；Rust SDK 宿主表归一化删不可达兜底、ABI 收口（`ui_post` 去 caller 往返、删 `buf_live_alive`）、wake 表分片与 `plugin_test_host` 拆分；sysinfo 调度器虚拟时钟与采样按需刷新、图标 Logo 单趟直渲；`ModuleLoader` 导入路径去重复解析、`ModuleCache` 读路径单份驻留、`AppEvents` 投递单趟；工具链 `gnVerify` 单次 GN 生成与 patch 引擎收口。

## 工期

共 25 个工期、167 张卡。

<!-- plan:phase start -->
| 工期 | 名称 | 卡数 | 待开发 | 进行中 | 待审查 | 已归档 |
|---|---|---|---|---|---|---|
| P01 | 骨架、同步与工具台 | 8 | 0 | 0 | 3 | 5 |
| P02 | macOS 客户端内核 | 9 | 0 | 0 | 9 | 0 |
| P03 | 插件 C ABI 与 Rust SDK | 12 | 0 | 0 | 12 | 0 |
| P04 | Tier A 原生 GN 裁剪与资源内嵌 | 5 | 2 | 0 | 3 | 0 |
| P05 | V8 分层裁剪与 Graphite + Dawn | 4 | 4 | 0 | 0 | 0 |
| P06 | Tier B 特征补丁原子裁剪 | 11 | 11 | 0 | 0 | 0 |
| P07 | Tier C 深水区微内核裁剪 | 6 | 6 | 0 | 0 | 0 |
| P08 | Linux 客户端 | 3 | 2 | 0 | 1 | 0 |
| P09 | Windows 客户端 | 3 | 3 | 0 | 0 | 0 |
| P10 | Android 客户端 | 4 | 4 | 0 | 0 | 0 |
| P11 | iOS 客户端（无 JIT） | 4 | 4 | 0 | 0 | 0 |
| P12 | 升级、基准与客户端发布 | 5 | 3 | 0 | 2 | 0 |
| P13 | 窗口服务、托盘与跨平台形态 | 7 | 0 | 0 | 7 | 0 |
| P14 | 应用脚手架、SVG 图标裁剪与跨 5 端 CLI | 8 | 3 | 0 | 5 | 0 |
| P15 | 参考应用、离屏渲染与 AI 自动化 | 7 | 3 | 0 | 4 | 0 |
| P16 | 主脚本、内置模块与能力模型 | 10 | 0 | 0 | 10 | 0 |
| P17 | 架构收口：单表、单一 DTO 与分层归位 | 9 | 0 | 0 | 9 | 0 |
| P18 | 性能、复杂度与架构深度重构 | 8 | 0 | 0 | 8 | 0 |
| P19 | 启动脚本模块的 V8 Code Cache | 1 | 0 | 0 | 1 | 0 |
| P20 | 产品架构演进与极致体验 | 10 | 1 | 0 | 9 | 0 |
| P21 | 深层零轮询、单趟流式 I/O 与热路径清零 | 4 | 0 | 0 | 4 | 0 |
| P22 | Fearless SIMD 数据并行加速 | 2 | 0 | 0 | 2 | 0 |
| P23 | 跨界热路径、窗口原生层与工具链深度清零 | 4 | 0 | 0 | 4 | 0 |
| P24 | 并发通道去退化、SDK 借用零句柄与构建核验加速 | 4 | 0 | 0 | 4 | 0 |
| P25 | 热路径零分配、锁收敛与工具链单趟化 | 19 | 10 | 0 | 9 | 0 |
<!-- plan:phase end -->

## 卡片格式与编号

文件名遵循 `PPMM_主题.md`（`PP` 为两位工期号，`MM` 为两位序号，如 `0101_workspace_skeleton.md`）。

每张卡顶部三行固定为 `目标包:`、`目标文件:`、`前置依赖:`，正文固定五段：

1. 一、闭环目标
2. 二、核心设计与规范要求
3. 三、测试
4. 四、相对参考路径
5. 五、验收标准与执行命令

## 实现参考

- `./engine/src/`：内核源码树，发行 tag `160.0.8195.35`，由 `bun script/chromiumSync.js --init --sync` 拉取；卡片里形如 `./engine/src/<路径>:<行号>` 的引用都对着它。GN 开关、`//content` 的单进程与各平台视图宿主、iOS 对 BrowserEngineKit 的依附点都在这里。
- `./engine/src/v8/`：tag 的 DEPS 钉住的 V8。快速调用、弱回调、外部 backing store 的头文件，以及 `v8_enable_lite_mode`、`v8_enable_drumbrake` 的推导链。
- `./engine/src/third_party/depot_tools/`：同一次同步带进来的 `gclient`、`gn` 与 `ninja`，版本与 tag 一致。
- [napi-rs](https://github.com/napi-rs/napi-rs)：插件注册、借用与拥有成对的缓冲类型、外部 backing store 的参考。它没有用 V8 快速调用，异步靠每个插件一份进程级 Tokio。
- [deno](https://github.com/denoland/deno) 的 `deno_core`：过程宏、快速调用签名推导、异步任务在 JS 线程上立即轮询的参考。

## 派发与验收

开发严格执行 `./AGENTS.md`：

1. 开发前阅读 `./skill/rust.md` 或 `./skill/js.md` 规范；定位符号优先使用 `./search.sh`。
2. 认领前置依赖已全部归档的卡片，移至 `issue/ing/` 后开发。
3. 完成后运行 `./test.sh` 与 `./sh/clippy.sh`（禁用 `allow` 绕过警告），开子代理按规范审查优化，并按 `./skill/doc.md` 修订文档后归档。
