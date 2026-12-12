# 2009 site_loader Range/HEAD 按需读取与 macOS 拖拽 MoveTo 去同步重绘

目标包: `embed/client`, `embed/rust/core`, `embed/platform/mac`
目标文件: `embed/client/site_loader.cc`, `embed/client/loader_support.cc`, `embed/rust/core/src/site.rs`（1801 后；当前 `embed/rust/site/src/{lib.rs,ffi.rs}`）, `embed/include/web0_site.h`, `embed/platform/mac/window_mac.mm`
前置依赖: 1801

## 一、闭环目标

修两条高频路径的浪费：

1. `SiteLoader::File` 先 `site->Read(path)` 把整文件读进 `Answer::File { bytes }`，再对 `HEAD` 丢掉正文、对 `Range` 截一个切片；`<video>`/`<audio>` 的分段播放会把 GB 级文件整读进 RAM。
2. `WindowMac::MoveTo` 先 `GetContentBoundsInScreen()` 再 `[window_ setFrame:... display:YES]`，纯平移也强制 AppKit 同步重绘；`SetContentBoundsInScreen` 在尺寸未变时同样走 `display:YES`。

## 二、核心设计与规范要求

1. **`Site` 暴露 `(offset, len)` 与 `head`，不再先读整文件**
   - `Site::read` 增加 `Range { offset: u64, len: u64 }` 与 `head: bool`：目录后端在 `target` 后 `File::open` + `metadata` 取总长，`HEAD` 只回 `mime`/`charset`/总长并读 0 字节；`Range` 用 `seek` + `take(len)` 只读目标区间，非法区间回 `ERR_REQUEST_RANGE_NOT_SATISFIABLE` 所需的标记。
   - `web0_site_answer_t` 增加 `size`（总字节数）与 `range_ok`/`range_why` 语义；`web0_site_read` 增加 `(offset, len, head)` 参数（与 2004 的归档后端共用同一签名），不新增第二套读取函数。
   - `SiteLoader::File` 直接把 `(offset, len)` 交给 `MemoryLoader::SendBytes`，`Range` 的 `Content-Range` 用 `size` 计算；只有 `len > 256KB` 的常规 `GET` 走 `mojo::DataPipeProducer` + `FileDataSource` 分块，小响应沿用现有写出路径，2301 再把 ≤64KB 改成同步直写。
2. **`WindowMac` 纯平移走 `setFrameOrigin:`**
   - `WindowMac::MoveTo(origin)` 用当前 `window_.frame` 与内容区偏移算新原点，调 `[window_ setFrameOrigin:]`；不传 `display:YES`，`ScreenTop()` 一次算出。
   - `WindowMac::SetContentBoundsInScreen(bounds)` 在 `bounds.size() == GetContentBoundsInScreen().size()` 时同样走 `setFrameOrigin:`，尺寸变化才 `setFrame:display:YES`。

## 三、测试

- `site_loader`/`site` 测试：10MB 临时文件 `HEAD`（读入 0 字节）、`Range: bytes=0-1023`、尾部 `Range`（206 + 正确 `Content-Range`）、非法 `Range`（`ERR_REQUEST_RANGE_NOT_SATISFIABLE`）、`GET` 超过 256KB 流式、目录 `index.html`。
- macOS 拖拽压测：连续 120Hz `move(x, y)` 位置准确无漂移，`MoveTo` 不触发 `display:YES`。

## 四、相对参考路径

- `embed/client/site_loader.cc`
- `embed/client/loader_support.cc`
- `embed/rust/site/src/lib.rs`
- `embed/rust/site/src/ffi.rs`
- `embed/include/web0_site.h`
- `embed/platform/mac/window_mac.mm`
- `engine/src/net/base/file_data_source.h`

## 五、验收标准与执行命令

- `HEAD` 不读文件内容；`Range` 只读目标区间；`Range` 的 `Content-Length` 是区间长度、`Content-Range` 的总长来自 `size`。
- `WindowMac::MoveTo` 使用 `setFrameOrigin:`，纯平移无 `display:YES`；尺寸不变时 `SetContentBoundsInScreen` 同样不重绘。
- 执行 `cargo test -p web0_site`、`./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做；`cargo test -p web0_site` 与客户端单测可验，拖拽压测在 macOS 本机）。

- 前提核对：`embed/client/site_loader.cc` 的 `SiteLoader::ReadOf` 直接 `site->Read(path)`，`SiteLoader::File` 先 `TakeBytes()` 再解析 `Range` 并在 `SendBytes(..., offset, len, head)` 里截取；`embed/rust/site/src/lib.rs` 的 `file()` 用 `fs::read`，`Answer::File` 只有 `bytes`，无 `size`/区间；`embed/include/web0_site.h` 的 `web0_site_read` 只有 `path`。`window_mac.mm` 的 `SetContentBoundsInScreen` 无条件 `setFrame:display:YES`，`MoveTo` 调它。
- 已修：目标文件从 `embed/rust/core/src/site.rs` 改为 1801 前后的两条路径；补 `embed/rust/site/src/ffi.rs` 与 `embed/include/web0_site.h`；删“超长区间按固定块大小流式”的含混说法，明确 `Range` 精确读、只有 `GET > 256KB` 才流式；行号 `window_mac.mm:425-434` 改成 `WindowMac::MoveTo`/`SetContentBoundsInScreen`。
- 排序：本卡（`Site::read` 区间签名 + `SendBytes` 传区间）→ 2301（`MemoryLoader::SendBytes` 的 ≤64KB 同步快路径与 HEAD 零管道）；1801（site 合并）→ 本卡；本卡（区间签名）→ 2004（归档后端实现同一区间接口）。
- 与 P18/P19 重叠：1801 合并 site crate、1901 迁 host_channel 都不改 `Site::read` 的区间语义，但会改路径；本卡是 `web0_site_read` 的唯一签名变更点，2004 不得再改一次。
- 结论：保留，A 类。
