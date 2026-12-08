# 0205 应用目录与自定义协议

目标包: embed
目标文件: ./embed/client/protocol_factory.h, ./embed/client/protocol_factory.cc
前置依赖: 0202

## 一、闭环目标

配置里的 `app` 指向一个本地目录，客户端把它映射成 `app://` 站点：页面拿到真实的 Origin、正确的 MIME、按段的范围请求，可以像线上站点一样用 `fetch` 相对路径与 Service Worker。

## 二、核心设计与规范要求

1. scheme 注册走 `ContentClient::AddAdditionalSchemes`，不走手动 `AddStandardScheme`：content 在 `ContentMainRunner::Initialize` 内自动调用，随后锁定注册表，锁定后再注册会断言。登记为 standard 加 secure，页面因此拿到形如 `app://localhost` 的真实 Origin。
2. 导航钩子是 `ContentBrowserClient::CreateNonNetworkNavigationURLLoaderFactory(scheme, FrameTreeNodeId)`，返回 `mojo::PendingRemote`，没有 frame 参数。旧名 `RegisterNonNetworkNavigationURLLoaderFactories` 在 161 已不存在。子资源用 `RegisterNonNetworkSubresourceURLLoaderFactories`，worker 脚本还必需 `RegisterNonNetworkWorkerMainResourceURLLoaderFactory` 与 `RegisterNonNetworkServiceWorkerUpdateURLLoaderFactories`，名字以头文件为准。
3. 最小实现照 WebUI 的样板：factory 继承 `network::SelfDeletingURLLoaderFactory`，`CreateLoaderAndStart` 在 UI 线程直接完成响应。响应头填状态码、MIME 与缓存头，数据经 mojo 数据管道写入。
4. 路径安全：解析后的路径必须落在配置的目录内，拒绝 `..`、符号链接逃逸与绝对路径。只读。解析单独成一个不碰 mojo 的纯函数：1601 的主脚本模块加载器不经过 URL 加载器，但读的是同一个目录，复用这个函数，不抄第二份规则。
5. MIME 按扩展名查表，未知类型按 `application/octet-stream`。`wasm`、`mjs`、`webmanifest` 在表里。
6. 范围请求：先支持单段 `bytes=a-b`，音视频拖动够用；多段不做。
7. `file://` 与 `app://` 的分工写进 README：前者适合单个文件的快速预览，后者适合当作一个站点运行的应用。
8. 协议只读，不提供写入。写文件走插件。

## 三、测试

- 集成测试：`app://localhost/index.html` 加载，断言响应头与状态码；页面内 `fetch` 同 scheme 资源带 `Origin` 头。
- worker 脚本与服务工作者更新经协议加载成功。
- 逃逸路径（`../`、编码后的 `..`、符号链接）返回拒绝。

## 四、相对参考路径

- `./engine/src/content/public/common/content_client.h:168`
- `./engine/src/content/common/url_schemes.cc:60`
- `./engine/src/content/common/url_schemes.cc:138`
- `./engine/src/content/public/browser/content_browser_client.h:1862`
- `./engine/src/content/browser/webui/web_ui_url_loader_factory.cc:259`
- `./engine/src/content/browser/webui/web_ui_url_loader_factory.cc:328`
- `./engine/src/content/common/web_ui_loading_util.cc:103`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 后，集成测试全绿。
