# 2009 site_loader Range/HEAD 按需零全量读取与 macOS 拖拽 MoveTo 去同步重绘

目标包: `embed/client`, `embed/rust/core`, `embed/platform/mac`
目标文件: `embed/client/site_loader.cc`, `embed/rust/core/src/site.rs`, `embed/platform/mac/window_mac.mm`
前置依赖: 1801

## 一、闭环目标

修复客户端 I/O 与窗口交互两条高频热路径上的显著空间/渲染浪费：

1. **`app://localhost/` 整文件全量读入内存**：当前 `site_loader.cc` 对 `HEAD` 请求与 HTTP `Range` 请求（如 `<video>`/`<audio>` 分段播放大文件）都会先调用 `site->Read(path)` 将整文件全部读入 RAM 并跨 FFI 拷贝，随后才丢弃正文（`HEAD`）或截出其中一个切片（`Range`）。
2. **macOS 拖拽 60–120Hz 强制全窗重绘**：当前 `WindowMac::MoveTo` 每次移动窗口都先查 `GetContentBoundsInScreen()` 再调 `[window_ setFrame:frame display:YES]`，对纯平移操作强制 AppKit 同步重绘窗口框架并重复查询 `[NSScreen screens].firstObject`。

## 二、核心设计与规范要求

1. **`site_loader.cc` + `embed/rust/core/src/site.rs` 按需读取与流式 Range**
   - **`HEAD` 零字节读取**：`SiteLoader::Start` 将 `head` 标志传入 `ReadOf`；`site` 层对 `HEAD` 仅执行 `open` + `fstat` 获取 `mime`、`charset` 与文件总字节数，读取 0 字节文件内容。
   - **`Range` 按区间读取**：在 `ThreadPool` 后台线程解析 `Range` 头后，直接向 `site` 传入 `(offset, len)` 执行 `seek` + 精确读取对应区间（超长区间按固定块大小流式写入 `mojo::DataPipeProducer`），空间复杂度从 $O(\text{file\_size})$ 降为 $O(\min(\text{range\_len}, \text{chunk}))$。
   - **大文件常规 `GET` 流式输出**：超过阈值（如 256KB）的本地文件不再一次性 `fs::read` 进单一堆缓冲，改由 `mojo::DataPipeProducer` + `FileDataSource` 分块流式推送，降低峰值内存与首字节延迟（TTFB）。
2. **`embed/platform/mac/window_mac.mm:425-434` 纯平移走 `setFrameOrigin:`**
   - `WindowMac::MoveTo(const gfx::Point& origin)` 直接基于当前 `window_.frame` 与内容区偏移算出新原点后调用 `[window_ setFrameOrigin:new_origin]`（零 `display:YES` 同步重绘、单次 `ScreenTop()` 计算）。
   - `WindowMac::SetContentBoundsInScreen(const gfx::Rect& bounds)` 在内容尺寸未变化时同样走 `setFrameOrigin:`，仅在尺寸变化时调用 `setFrame:display:YES`。

## 三、测试

- `site_loader` 单测与集成测试覆盖：对 10MB 临时文件发 `HEAD`（验证内存读入为 0 字节）、发 `Range: bytes=0-1023` 与尾部 `Range`（验证精确返回 206 及 `Content-Range` 且不读取全文件）、非法 `Range` 返回 `ERR_REQUEST_RANGE_NOT_SATISFIABLE`。
- macOS 拖拽压测验证连续 120Hz `move(x, y)` 窗口位置准确、无坐标漂移且主线程重绘耗时下降。

## 四、相对参考路径

- `embed/client/site_loader.cc`
- `embed/client/loader_support.cc`
- `embed/rust/site/src/lib.rs`
- `embed/platform/mac/window_mac.mm`

## 五、验收标准与执行命令

- `HEAD` 请求不读取文件内容；`Range` 请求仅读取目标字节区间，大文件不再整文件入内存。
- `WindowMac::MoveTo` 使用 `setFrameOrigin:`，不再触发 `display:YES`。
- 执行 `./test.sh` 与对应 C++/Rust 测试全绿。
