# 2301 MemoryLoader 小响应同步直写与 macOS WindowMac 屏幕高度缓存、去 Block 回调

目标包: `embed/client`, `embed/platform/mac`
目标文件: `embed/client/loader_support.cc`, `embed/client/loader_support.h`, `embed/platform/mac/window_mac.mm`, `embed/platform/mac/window_mac.h`
前置依赖: 2009

## 一、闭环目标

消除本地协议加载器小响应的多余 Mojo 异步对象，以及 macOS 原生窗口热路径的 WindowServer IPC 与 Objective-C Block 堆分配：

1. `MemoryLoader::SendBytes` 对每个 200 字节的 `web0:<plugin>` ESM 存根、小静态资产或 403/404 都无条件堆分配 `mojo::DataPipeProducer`、`BytesSource` 与 `base::DoNothingWithBoundArgs` 并挂异步 watcher；`HEAD` 仍先 `mojo::CreateDataPipe` 再 `producer.reset()`。
2. `ScreenTop()` 每次坐标换算都读 `[NSScreen screens].firstObject`，`GetWindowBoundsInScreen`/`GetContentBoundsInScreen`/`SetContentBoundsInScreen`/`MoveTo` 在 60–120Hz 拖拽期间每帧分配 `NSArray` 并查 WindowServer。
3. `Web0Window` 为每个窗口持有 `onClose`、`onLeaveFullscreen`、`onZoom`、`onEvent`、`onCloseAsk` 五个 ObjC 堆 Block。

## 二、核心设计与规范要求

1. **`MemoryLoader::SendBytes` 同步小响应与 `HEAD` 零管道**
   - `!head && len <= kSmallBodyMax`（64KB）时：`mojo::CreateDataPipe(len, producer, consumer)` 让容量一次容纳正文，先 `client_->OnReceiveResponse(...)` 交出 `consumer`，再在同一个 `SendBytes` 调用里 `producer->WriteAllData(base::span<const uint8_t>(data + offset, len))` 并立即 `producer.reset()`；不构造 `mojo::DataPipeProducer`/`BytesSource`，不挂 watcher。
   - `len > kSmallBodyMax` 仍走 `mojo::DataPipeProducer` + `BytesSource` 分块。
   - `head == true` 不创建 `DataPipe`，传空 `mojo::ScopedDataPipeConsumerHandle`（Mojo 允许空，表示无正文），`CompleteBytes(0)`；`Content-Length` 仍是 GET 的长度。
2. **`ScreenTop()` 缓存与去 Block**
   - `g_screen_top` 首次读 `[NSScreen screens].firstObject` 的 `visibleFrame` 顶部，注册一次 `NSApplicationDidChangeScreenParametersNotification` 刷新；`ScreenTop()` 降为一条 `CGFloat` 读取。
   - `Web0Window` 持有单个 `raw_ptr<WindowMac> owner_`（`~WindowMac()` 清零），事件回调直接调 `WindowMac` 的 C++ 方法，删除 5 个 `@property` Block 的堆拷贝/释放；关闭询问走返回值而非 Block。

## 三、测试

- `site_loader`/`plugin_loader` 集成：0B、<64KB、>64KB、`HEAD` 四种响应体的状态码、`Content-Length` 与正文；小响应路径不构造 `mojo::DataPipeProducer`（计数断言）。
- macOS 窗口：创建、移动、缩放、全屏退出、菜单缩放、关闭询问、销毁顺序；外接显示器参数变更后 `ScreenTop()` 正确。

## 四、相对参考路径

- `embed/client/loader_support.cc`
- `embed/client/loader_support.h`
- `embed/platform/mac/window_mac.mm`
- `embed/platform/mac/window_mac.h`
- `engine/src/mojo/public/cpp/system/data_pipe.h`
- `engine/src/mojo/public/cpp/system/data_pipe_producer.h`

## 五、验收标准与执行命令

- `MemoryLoader::SendBytes` 对 `!head && len <= 64KB` 不 new `mojo::DataPipeProducer`、不 new `BytesSource`；`head` 不调 `mojo::CreateDataPipe`。
- `ScreenTop()` 不读 `[NSScreen screens]`；`Web0Window` 无 5 个 Block 属性。
- 执行 `./test.sh`、`./sh/clippy.sh` 与 GN 目标 `web0_client_test`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：客户端 C++ 单测可验，macOS 窗口在真机跑）。

- 前提核对：`MemoryLoader::SendBytes` 仍无条件 `mojo::CreateDataPipe(0u, ...)`，`head` 只 `producer.reset()`，非 head 一律 `std::make_unique<mojo::DataPipeProducer>` + `BytesSource` + `base::DoNothingWithBoundArgs`；`mojo::DataPipeProducer` 本身没有 `WriteAllData`，同步写要用 `mojo::ScopedDataPipeProducerHandle::WriteAllData(base::span<const uint8_t>)`（`engine/src/mojo/public/cpp/system/data_pipe.h`）。`window_mac.mm` 的 `ScreenTop()` 仍 `[NSScreen screens].firstObject`，`Web0Window` 仍有 5 个 Block `@property`。
- 已修：明确 `kSmallBodyMax`/`WriteAllData` 的落点与“先交 consumer 再写”的顺序；`head` 改为不建 `DataPipe`；行号（`loader_support.cc:94-150`、`window_mac.mm:164-179/14-44/250-264`）改为 `MemoryLoader::SendBytes`/`ScreenTop`/`Web0Window` 符号。
- 排序：2009（`Site::read` 区间 + `SendBytes` 收区间参数）→ 本卡；本卡的 ≤64KB 同步分支与 2009 的 >256KB 流式分支在同一个 `SendBytes` 内按 `len` 分流，不各写一套。
- 与 P22 重叠：无；2201/2202 不碰 Mojo 加载器与 macOS 窗口。
- 结论：保留，A 类。
