# macOS 基线体积

web0 客户端在 macOS 上的第一份体积基线。之后每项裁剪都拿它对照。

数字来自本机实测，2026-12-08。量法在后，各平台的基线文件沿用同一口径。

## 构建与环境

| 项 | 值 |
|---|---|
| 内核 | Chromium 161.0.8207.0 |
| 构建键 | `161.0.8207.0-aarch64-apple-darwin-9b9d4e316b28` |
| 特性 | `preset-full,jit`，78 项里 57 项开 |
| 编译 | official，`symbol_level=0`，ccache |
| 机型 | Apple M2 Max，12 核，64 GB |
| 系统 | macOS 27.2.1 |

产物是 `web0.app`：一个可执行文件，加 pak、ICU 数据、V8 快照三个资源。没有框架，也没有辅助程序。

全量构建 37081 步，本机约 75 分钟。

## 量法

- 裸体积：bundle 内全部文件的字节数之和。
- 压缩体积：`tar -cf - web0.app | zstd -19 -T0` 输出的字节数，zstd 1.5.7。
- 运行期文件：`*.pak`、`*.dat`、`*.bin` 各自的字节数。

下文 MB 都是 1048576 字节。

## 整体

| 项 | web0 | Chrome 158 |
|---|---|---|
| 裸体积 | 163.6 | 751.9 |
| 文件数 | 6 | 385 |
| 压缩体积 | 55.1 | 281.0 |

Chrome 是本机安装的 158.0.8127.108，只含当前版本的文件。

## 160.0.8195.35 上的复量

2026-12-16 树从 `161.0.8207.0` 换到 stable 的 `160.0.8195.35`，同法复量。构建键 `160.0.8195.35-aarch64-apple-darwin-9b9d4e316b28`，特性 `preset-full,jit`，其余环境同上。全量构建 34074 步，本机约 115 分钟（同时有别的构建，负载 70–200）。

| 项 | web0（160） | web0（161 基线） | Chrome 159 |
|---|---|---|---|
| 裸体积 | 163.8 | 163.6 | 754.2 |
| 文件数 | 7 | 6 | 383 |
| 压缩体积 | 55.1 | 55.1 | 282.3 |

Chrome 是本机安装的 159.0.8154.107，只含当前版本的文件（包里还留着 `158.0.8127.108` 与 `159.0.8154.59` 两份旧框架，已排除）。

运行期文件，单位 MB：

| 文件 | 160 | 161 基线 |
|---|---|---|
| `Contents/MacOS/web0` | 146.4 | 146.3 |
| `icudtl.dat` | 10.2 | 10.2 |
| `web0.pak` | 6.5 | 6.5 |
| `v8_context_snapshot.arm64.bin` | 0.7 | 0.7 |
| `plugin/example/libweb0_example.so` | 0.05 | 无 |

第七个文件是 1609 起随包的示例插件。两个内核版本之间体积持平，比例也没变：裸体积是 Chrome 的 22%，压缩后是 20%。下文各节的归因与可剪余量仍是 2026-12-08 在 161 上的量法，160 上没有重做。

## opt-size 档

特性加一项 `opt-size`（`optimize_for_size = true`），其余与基线相同。构建键 `161.0.8207.0-aarch64-apple-darwin-ab9042bf29da`，2026-12-08 实测：

| 档 | 可执行文件 | 裸体积 | `zstd -19` |
|---|---|---|---|
| 默认（`preset-full,jit`） | 146.3 | 163.6 | 55.1 |
| `opt-size` | 127.2 | 144.6 | 49.6 |

可执行文件少 19.0 MB，降 13%；压缩后少 5.5 MB。资源三个文件两档一样。客户端启动、空闲、退出都正常。

## 运行期文件

web0，单位 MB：

| 文件 | 大小 |
|---|---|
| `Contents/MacOS/web0` | 146.3 |
| `icudtl.dat` | 10.2 |
| `web0.pak` | 6.5 |
| `v8_context_snapshot.arm64.bin` | 0.7 |

Chrome 158，单位 MB：

| 文件 | 大小 |
|---|---|
| `resources.pak` | 22.9 |
| `icudtl.dat` | 10.3 |
| 220 个 `locale.pak` | 50.6 |
| 其余 pak 与快照 | 11.9 |

## 对照

- web0 的裸体积是 Chrome 的 22%，压缩后是 20%。
- web0 的可执行文件占裸体积的 89%，资源只占 11%。裁剪的余地主要在链接进来的代码里。
- web0 只有英文一种字符串，都合在 `web0.pak` 里；Chrome 的 220 个语言包合计 50.6 MB。
- ICU 数据两边几乎一样大：它是整份数据，不随特性裁剪。

## 体积归因

147.1 MB 的可执行文件里，代码占 129 MB。下表来自链接映射，2026-12-08 实测。

做法：在 `ninja -d keeprsp` 拿到的链接命令行上补一个 `-Wl,-map`，重链一次（同参数，产物字节数不变），按映射里存活符号的大小归因。ThinLTO 把代码合并进了临时目标文件，按目标文件归因失效，所以按符号名归因。

按段，单位 MB：

| 段 | 大小 |
|---|---|
| `__text` | 129.1 |
| `__const` | 6.3 与 5.1 两段 |
| `__cstring` | 4.0 |
| 其余（data、bss、objc 元数据、unwind） | 2.4 |

按顶层命名空间，存活符号合计 146.1 MB：

| 命名空间 | 大小 | 命名空间 | 大小 |
|---|---|---|---|
| `blink::` | 34.9 | `Sk` | 1.7 |
| `v8::` | 16.7 | `icu_` | 1.4 |
| `content::` | 7.4 | `perfetto::` | 1.4 |
| `std::__Cr::` | 3.6 | `cc::` | 1.3 |
| `net::` | 3.4 | `dawn::` | 1.3 |
| `webrtc::` | 3.3 | `gpu::` | 1.2 |
| `base::` | 2.6 | `network::` | 1.2 |
| `mojo::` | 2.3 | `device::` | 1.0 |
| `tint::` | 2.1 | `gl::` | 1.0 |
| `media::` | 1.7 | `ui::` | 0.9 |

其余的 51.8 MB 是一条长尾：C 库（dav1d、libvpx、BoringSSL、sqlite、FreeType、HarfBuzz）、匿名命名空间里的静态函数，以及以 `std` 容器为模板参数的实例化。

按能力，用更宽的符号匹配量：

| 能力 | 大小 | 现状 |
|---|---|---|
| `webrtc::` | 4.3 | 特性 `webrtc`，Tier B，等 0604 的补丁 |
| `tint::` 加 `dawn::` | 3.3 | Graphite 的着色器编译器与后端，按既定合成路径保留 |
| Perfetto | 1.4 ~ 3.1 | `//base` 无条件依赖，0706 |
| on_device_model 与 LiteRT | 2.2 | `//content` 无条件依赖，0609 |
| HSTS 预载表 | 0.75 | `include_transport_security_state_preload_list`，无卡 |
| Accessibility | 1.0 | 特性 `accessibility`，Tier B |
| Blink 的 Service Worker | 1.6 | 特性 `service-worker`，Tier B |
| ICU 代码 | 1.4 | 数据另计 10.2 MB |
| CDM 与 Widevine | 0.23 | 未进特性表 |
| Pepper 与 PPAPI | 0.03 | 上游已删，只剩桩 |

## 可剪的余量

2026-12-08 逐条在本构建上试过 `gn gen`：

| 参数 | 结果 | 量级 | 归属 |
|---|---|---|---|
| `optimize_for_size = true` | 可设 | 实测可执行文件 −19.0 MB（−13%），压缩后 −5.5 MB | 0401 的 `opt-size`，已量 |
| `include_transport_security_state_preload_list = false` | 可设 | 0.75 MB | 无卡，可进 0401 的剔除清单 |
| `produce_v8_compile_hints = false` | 可设 | 代码 0.08 MB，另省一次编译 | 无卡 |
| `generate_about_credits = false` | 可设 | 只省构建时间 | 无卡 |
| `enable_vr = false` | 可设 | 0.11 MB | 特性 `webxr` |
| `enable_swiftshader = false` | 被根构建图拒绝 | 产物 0 MB，省 1182 个目标文件 | 0401 已列，等 0201 的 `patch/rule/buildMount.js` |
| `safe_browsing_mode = 0` | 被根构建图拒绝 | 待量 | 同上 |
| `enable_pdf`、`enable_printing`、`enable_extensions` | 上游断言拒绝 | 待量 | 同上 |
| `enable_perfetto_trace_processor = false` | Perfetto 自己的断言拒绝 | 1.1 MB | 0706 |
| `enable_resource_allowlist_generation = true` | 工具链断言拒绝，要一条补丁 | pak 的 20% ~ 40% | 参考 Electron |

两条实测结论：

- SwiftShader 的 1182 个目标文件（146.8 MB 的对象文件）在链接后全部被 `-dead_strip` 掉，存活符号 0。关掉它省的是构建时间与磁盘，不是产物体积。
- 当前 81 个特性里，真正能改变产物的只有带上游参数的 19 个 Tier A 与 3 个 Tier B；其余 43 个只有补丁模块，补丁写好之前关掉它们，产物一模一样。

## 备注

- 2026-12-08 的基线收进了 0401 的三个剔除项，量得可执行文件从 147.07 MB 降到 146.27 MB：`include_transport_security_state_preload_list = false`（预载表 0.75 MB 的代码与数据）、`produce_v8_compile_hints = false`、`generate_about_credits = false`（后两个只省几十 KB 与一个构建步骤）。裸体积 164.4 → 163.6 MB，`zstd -19` 55.8 → 55.1 MB。三个参数都只改 `args.gn`，不进构建键。
- `preset-minimal` 的数字等 0403 的两个补丁落地后再补：它不含 `wasm` 与 `websocket`，这两个参数单独关掉都链接不过。
- `opt-size` 档的数字见上文那一节；它是另一份输出目录，全量 37096 步。
- 本机的 Chrome 当时正处在升版过程中，bundle 里同时有 158.0.8127.107 与 158.0.8127.108 两份框架。连旧版本一起量是 703 个文件、1499 MB，不是一份安装的真实体积，上表已把旧版本的文件全部排除。

## 运行期性能（1605）

同一个构建键，2026-12-12 本机实测。客户端以 `--test` 跑夹具，夹具在 `/tmp/web0_e2e_1605/`（不进仓库）。机型与系统同上。

| 项 | 值 | 量法 |
|---|---|---|
| 主脚本调一次窗口服务再拿到结果 | 0.118 ms | `bounds(win)` 顺序调 500 次取均值（含宿主线程投递、UI 线程执行、waker 回投） |
| 从 `open` 返回到 `ready` | 100 ms | 主脚本里 `Date.now()` 的差，含页面加载与首帧；窗口为普通 320×240 窗口 |
| 拖动 3 秒：页面 `move` 调用次数 | 361 | 页面在 `pointermove` 里直接调 `move`，不 `await`；rAF 节奏 ≈ 显示刷新 120 Hz |
| 拖动 3 秒：主脚本收到 `moved` 事件 | 353 | `on(['moved'], cb, win)` 计数；353 ≤ 361，事件与写合并没超过调用与帧数 |
| 1 万次 `move` 突发后主脚本收到的事件 | 2 | 写合并后 UI 线程只在少数几个 loop turn 里取最新值做 `setFrame`，事件再按通道合并 |

未测的项要 1202 的采集脚本或内部计数：UI 线程上单次任务超过 8 ms 的次数与精确渲染帧率、透传期间 `mousemove` 到页面回调的延迟与每秒条数、主脚本 isolate 的常驻内存增量。事件合并的自动化验证在宿主测试里：`TenThousandMovesAreOneDeliveryWithTheLastBounds`、`FocusAndBlurAreOneChannelOfState`、`TheCapDropsTheOldestMergeableEvent`、`ASequentialEventNeverMergesOrDrops`。

## 冷启动（2001）

同一个构建键，2026-12-13 本机实测，机型与系统同上。客户端以 `--test` 跑一个只打一行的入口（`/tmp/w0app/main.js`），量法是从 spawn 到标准输出首行 `host:`，两档各 100 次；改前用改动前的整包副本，同一条件。

| 项 | 改前 | 改后 |
|---|---|---|
| P50 | 87.39 ms | 88.47 ms |
| P95 | 90.50 ms | 90.57 ms |
| P99 | 91.39 ms | 91.22 ms |
| max | 91.62 ms | 94.78 ms |
| V8 初始化 → 首行 `host:`（P50） | 1.26 ms | 1.29 ms |

warm 下两档在噪声内相同：200 次启动里 `render process ready` 与 `V8 initialized` 每对相差 ≤0.01 ms，5 ms 轮询从未生效，2001 去掉的是冷启动尾部 0–10 ms（冷启动样本 ready 168.6 → V8 179.3 → host 190.3 ms）。
