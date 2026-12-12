# 0205 应用目录与自定义协议

目标包: embed, web0_site
目标文件: ./embed/rust/site/src/lib.rs, ./embed/rust/site/src/error.rs, ./embed/rust/site/src/ffi.rs, ./embed/rust/site/src/mime.rs, ./embed/rust/site/tests/site.rs, ./embed/rust/site/Cargo.toml, ./embed/rust/site/README.mdt, ./embed/rust/site/i18n/zh/README.md, ./embed/include/web0_site.h, ./embed/client/site.h, ./embed/client/site.cc, ./embed/client/site_loader.h, ./embed/client/site_loader.cc, ./embed/client/renderer_client.h, ./embed/client/renderer_client.cc, ./embed/client/content_client.h, ./embed/client/content_client.cc, ./embed/client/content_main_delegate.h, ./embed/client/content_main_delegate.cc, ./embed/client/browser_client.h, ./embed/client/browser_client.cc, ./embed/client/config.h, ./embed/client/config.cc, ./embed/BUILD.gn, ./Cargo.toml, ./Cargo.lock
前置依赖: 0202

## 一、闭环目标

配置里的 `app` 指向一个本地目录，客户端把它映射成站点 `app://localhost/`：页面拿到真实的 Origin、正确的 MIME 与单段的范围请求，相对路径的 `fetch`、Worker 与 Service Worker 都像线上站点一样可用。

照总纲第三节第 11 条分三层。哪个网址对应哪个文件、文件在不在应用的目录之内、读文件、按扩展名定类型，全在树内 Rust crate `web0_site` 里，规则只有这一份；C++ 是接 `//content` 的薄壳；不需要平台代码。Electron 把自定义协议交给应用自己登记回调，这里由客户端内置，应用不用写加载器。

## 二、核心设计与规范要求

1. 站点固定是 `app://localhost`，不带端口。协议、主机、端口对不上的请求不答复，日志一行。主机不参与映射：一个目录就是一个站点。
2. 协议登记在 `ContentClient::AddAdditionalSchemes`：standard（带主机，所以页面有 Origin）、secure（页面是安全上下文）、允许 Service Worker。`cors_enabled_schemes` 不加：站点的响应不带 CORS 头，别的来源本来也拿不到加载器，实测跨源 fetch 在渲染进程里就被 CORS 拒了。`//content` 在 `RegisterContentSchemes` 里调它，随后锁死登记表。Blink 自己的三张表要另外登记，在渲染进程客户端的 `RenderThreadStarted` 里，//content 调完它才锁（`render_thread_impl.cc:570`）：支持 `fetch`（`fetch_manager.cc:1041`，不在表里的协议连 `fetch` 都不让发）、允许 Service Worker（`service_worker_container.cc:374`）、允许进 Referrer。Chrome 对 `isolated-app:` 的登记就是这个样子（`chrome_content_renderer_client.cc:575`）。为此客户端多一个 `ContentRendererClient`，单进程下 //content 照样在渲染线程上调它（`content_main_runner_impl.cc:591`）。
3. 四个入口，都是 `ContentBrowserClient` 的虚函数，名字以 161 的头文件为准：
   - 导航：`CreateNonNetworkNavigationURLLoaderFactory(scheme, frame_tree_node_id)`，没有 frame 参数。旧名 `RegisterNonNetworkNavigationURLLoaderFactories` 在 161 已不存在。
   - 子资源：`RegisterNonNetworkSubresourceURLLoaderFactories`。只在发起方的 Origin 是 `app://localhost` 时登记：别的来源的页面拿不到这个协议的加载器，`<img src="app://...">`、`fetch` 在渲染进程里就失败。这是浏览器进程一侧的保证，不指望渲染进程守规矩。
   - worker 的主脚本：`RegisterNonNetworkWorkerMainResourceURLLoaderFactories`，同样只给应用的来源；Service Worker 的更新检查：`RegisterNonNetworkServiceWorkerUpdateURLLoaderFactories`，没有发起方可看。能登记 Service Worker 的只有应用自己的页面：脚本网址必须与页面同源。
4. 加载器是薄壳，照 WebUI 的样板：`network::SelfDeletingURLLoaderFactory`，`base::MakeSelfDeleting`。`CreateLoaderAndStart` 在界面线程收下请求，读盘交阻塞线程池，答复回到界面线程。回调不碰工厂自己：读盘的时候请求方可能已经走了，往断开的管道里发是空操作。
5. 路径映射与读文件在 Rust，`Site::read(path)`，输入是网址里编码过的路径，不碰 mojo：
   - 按斜杠切段，空段跳过，逐段做百分号解码，解码后必须是 UTF-8。
   - 拒绝 `.` 与 `..`，以及含斜杠、反斜杠、空字符、控制字符和 `<>:"|?*` 的段。规则五个平台一致，不留给各个平台的文件系统去表现差异。
   - 包含检查靠文件系统：候选路径先 `canonicalize`，结果必须以 `canonicalize` 过的应用目录开头。目录里的符号链接指向目录之内的照常给，指向外面的一律拒绝。根目录在 `Site::new` 里解析一次，`index.html` 也过同一道检查。
   - 目录以斜杠结尾的给里面的 `index.html`，没有就是没有；不以斜杠结尾的目录答「去 `sub/`」。文件路径后面多了斜杠的是没有。永远不列目录。
   - 答复三种：文件（类型与字节）、目录、没有（原因）。目录只说「要带斜杠的同一个路径」，新网址由 C++ 拼，Rust 不碰 URL。没有分两种说法：不存在，INFO 日志，`favicon.ico` 这类请求很常见；被拒绝，WARNING 日志，开发时看得到哪里不对。
   - 范围请求不进 Rust：整份字节交给发送那一步，由它按 `Range` 切。`//content/common` 的 `visibility = [ "//content/*" ]`，`webui::SendData` 与 `GetRequestedRange` 依赖不到，这一条因此自己写：`mojo::DataPipeProducer` 加一份从内存读的 `DataSource`，约五十行。
   - URL 里的 `..` 与 `%2e%2e` 由网址引擎在发请求之前就规范化掉了，Rust 这一道是第二层；真正到得了 Rust 的是编码的斜杠与反斜杠、`%00`、非 UTF-8 的段和符号链接，端到端测的就是这些。
6. MIME 按扩展名查 Rust 里的表，未知类型按 `application/octet-stream`。`wasm` 是 `application/wasm`，`mjs` 是 `text/javascript`，`webmanifest` 是 `application/manifest+json`。`text/*` 与 SVG 带 `charset=utf-8`：没有别处可以声明编码的 `.txt`，默认编码不是 UTF-8，中文会乱。
7. 响应头：状态码、`Content-Type`、`Accept-Ranges: bytes`。范围请求是 206，带 `Content-Range`；多段与越界回 `ERR_REQUEST_RANGE_NOT_SATISFIABLE`，页面拿到 `TypeError`。目录是 301，照 `file_url_loader_factory.cc` 的做法自己拼 `net::RedirectInfo`（`new_method`、`status_code`、`new_url`），再在 `FollowRedirect` 里把新路径重读一遍。没有的路径是 404，被拒绝的是 403，正文一行说明；`HEAD` 与 `GET` 给同一套头、不带正文；其余方法是 405。`Content-Length` 在发送那一步写进头里，`HEAD` 也报得出来。不设缓存头：非网络协议的响应不经过网络服务的缓存，每次都读盘，改了文件刷新就是新的。
8. 跟 `file://` 的分工：`file://` 是单个文件的快速预览，遵守同源策略，页面取不到别的本地文件；`app://` 是当作一个站点运行的应用。配置里写了 `app`，`start` 就从站点根算起一个相对路径，没写 `start` 开 `app://localhost/`；`app` 指的不是目录是配置错误，退出码 2。命令行的位置参数照旧是文件或网址，不进站点。
9. 协议只读，不提供写入。写文件走插件。
10. Rust 照 `./skill/rust.md`：零依赖，不用 `unwrap`，不 `panic`，错误在 `error.rs`；映射是单次循环，路径只在需要时分配。C 接口的错误原因是一段静态文本，直接指给 C++，不经过调用方的缓冲区，`web0_policy.h` 里截断到缓冲区的 `put_error` 这里用不上，也就不抄一份。
11. 没做的，记在这里免得当成漏了：
    - V8 的代码缓存（`code_cache_schemes`）：每次导航都重新编译脚本，量过启动时间再说。
    - `frame-ancestors`：别的来源的页面可以把 `app://localhost/...` 嵌进 iframe，读不到内容，但里面的页面照常跑。应用自己在响应头上加不了（协议是客户端的），要挡就是配置项，等有需求再开卡。
    - 大文件：整个文件读进内存再写进 mojo 管道，超过 4 GiB 的回 `ERR_INSUFFICIENT_RESOURCES`。应用资源不该有这么大。
    - Android 与 iOS 的资源不在普通目录里（在 APK、bundle 里），`Site::new` 的来源到打包那两期再抽象。
    - `canonicalize` 与读文件之间有一瞬的窗口：把校验过的路径换成指向外面的符号链接，读到的就是外面的文件。前提是有人能写应用的目录，那时应用本身已经被改了；`//content` 的 `file://` 加载器是同一个做法。要彻底关掉得按段 `openat` 加 `O_NOFOLLOW`，树内 Rust 不能引 `libc`，等有需求再说。

## 三、测试

- `cargo test -p web0_site`，14 个测试加文档测试 1 个，集成测试在 `tests/site.rs`，用临时目录：
  - 映射：根目录给 `index.html`，子目录带斜杠给子目录的 `index.html`，不带斜杠答去处，深层路径，空段不算，百分号解码（空格、中文、字面的 `%`）。
  - 拒绝：`.`、`..`、编码过的 `%2e%2e`、`%2f`、`%5c`、空字符、控制字符、`<>:"|?*`、不是 UTF-8 的段，各有各的说法；文件路径多一个斜杠是「不是目录」，目录里没有 `index.html` 是「不在」。
  - 符号链接：指向目录之内的照给，指向目录之外的拒绝。
  - `Site::new`：不存在、不是目录各是错误，错误文案逐字对。
  - MIME 表：`wasm`、`mjs`、`webmanifest`、`html`、大写扩展名、没有扩展名、未知扩展名。
  - C 接口：建表、读、三种答复、自由、重复自由、不是 UTF-8 的路径、坏的根。
- 端到端，客户端 `--test` 指向带 `app` 的配置，退出码 0：
  - `app://localhost/` 打开 `index.html`，`location.origin` 是 `app://localhost`，`isSecureContext` 为真，`document.contentType` 是 `text/html`。
  - `fetch` 相对路径取到 `data.json` 与中文的 `.txt`（读回的字符是对的），响应头有 `Content-Type` 与 `Accept-Ranges`。
  - 范围请求：`Range: bytes=2-5` 是 206，`Content-Range` 是 `bytes 2-5/10`，正文是第 2 到 5 个字节；多段与越界都是 `TypeError`，日志里没有留下一个读了一半的答复。
  - Worker（module）取到脚本并在里面 `fetch`；Service Worker 登记成功，`ready` 之后重载一次页面受它控制，它答的 `from-sw.txt` 是工作线程自己写的正文。
  - 导航到不带斜杠的目录落在带斜杠的网址上。
  - 查询串与片段不进文件名（`data.json?x=1` 得的是 `data.json`）；`HEAD` 是 200，头与 `GET` 一样，`Content-Length` 是文件的长度，没有正文；`POST` 是 405，正文一行说明。
  - 没有 `app` 时请求 `app://localhost/` 失败，客户端不崩。
  - 逃逸：编码的斜杠（`..%2f`）、编码的反斜杠（`..%5c`）、`%00`、`%7c`、不是 UTF-8 的段都是 403，符号链接 `link.txt` 是 403「outside the site」，`file://` 由渲染进程自己拒；日志里各有一行。`..` 与 `%2e%2e` 在网址引擎里就规范掉了，落到的是站内别的路径（404），这一层只由引擎的单元测试覆盖。
  - 跨源读保护：`http://127.0.0.1` 上的页面 `fetch`、`<img>`、`<script>` 取 `app://localhost/` 的文件都失败，页面自己的日志里没有文件内容。
  - 配置：`app` 指向不存在的目录、指向文件，退出码 2，原因带文件名；`start` 相对站点根；命令行位置参数仍开 `file://`。
- 没有自动化、留给人工验收的：视频拖动进度条的真实手感，页面上点中文文件名的链接。
- 构建与依赖：`bun script/build.js` 退出码 0 无告警，`gn check //web0:web0_client` 通过（`site_loader.h` 让 `//mojo/public/cpp/bindings` 成了 public dep）。

## 四、相对参考路径

- `./engine/src/content/common/url_schemes.cc:54`
- `./engine/src/content/public/common/content_client.h:168`
- `./engine/src/content/public/browser/content_browser_client.h:1861`
- `./engine/src/content/public/browser/content_browser_client.h:1875`
- `./engine/src/content/public/browser/content_browser_client.h:1887`
- `./engine/src/content/public/browser/content_browser_client.h:1898`
- `./engine/src/content/browser/loader/navigation_url_loader_impl.cc:2281`
- `./engine/src/content/browser/webui/web_ui_url_loader_factory.cc:259`
- `./engine/src/content/browser/webui/web_ui_url_loader_factory.cc:328`
- `./engine/src/content/common/web_ui_loading_util.cc:143`
- `./engine/src/content/common/web_ui_loading_util.cc:154`
- `./engine/src/content/common/web_ui_loading_util.cc:171`
- `./engine/src/services/network/public/cpp/self_deleting_url_loader_factory.h:25`
- `./engine/src/content/renderer/render_thread_impl.cc:570`
- `./engine/src/content/app/content_main_runner_impl.cc:591`
- `./engine/src/third_party/blink/renderer/core/fetch/fetch_manager.cc:1041`
- `./engine/src/third_party/blink/renderer/modules/service_worker/service_worker_container.cc:374`
- `./engine/src/chrome/renderer/chrome_content_renderer_client.cc:575`
- `./engine/src/content/browser/service_worker/embedded_worker_instance.cc:948`
- `./engine/src/content/common/origin_util.cc:18`
- `./engine/src/url/url_util.cc:108`
- `./engine/src/net/url_request/redirect_info.h:37`
- `./engine/src/content/browser/loader/file_url_loader_factory.cc:517`
- `./engine/src/content/browser/loader/file_url_loader_factory.cc:405`
- `./engine/src/content/renderer/local_resource_url_loader_factory.cc:120`
- `./engine/src/mojo/public/cpp/system/data_pipe_producer.h:56`
- `./engine/src/mojo/public/cpp/bindings/self_owned_receiver.h:144`
- `./engine/src/url/gurl.h:57`
- `./engine/src/url/url_canon.h:1027`

## 五、验收标准与执行命令

- `cargo test -p web0_site` 全绿；`bun script/build.js`、`gn check //web0:web0_client`、`./test.sh`、`./sh/clippy.sh` 通过，上述端到端用例全过。
- 特性关闭的构建不另出：本卡没有新增特性。
