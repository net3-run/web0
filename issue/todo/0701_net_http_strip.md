# 0701 网络栈裁剪 net-http 与 http3-quic

目标包: patch, embed
目标文件: ./patch/rule/netTrim.js, ./patch/lib/ruleRegistry.js, ./embed/client/browser_client.cc
前置依赖: 0205, 0403

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：QUIC 剥离要改 `//net`，net-http 要改客户端并实跑。

- 前提核对：`//net` 没有 QUIC 编译开关（只有 `enable_quic_proxy_support` 的 buildflag），`quic/` 与 `http_stream_pool_quic_attempt` 都在无条件 sources；BoringSSL 是 `//base` 的无条件依赖。
- 前提不成立已重写：`net-http` 不能靠「`ContentClient::AddAdditionalSchemes` 只登记 `app://`」实现——http(s) 是内建 scheme，仍由网络服务处理，客户端现在也没有拦它。改为在 `ContentBrowserClient::WillCreateURLLoaderFactory` 里给 http(s) 装一个恒失败的 factory（子资源与导航都覆盖），导航侧也可用 `WillCreateURLLoaderRequestInterceptors`（只覆盖导航）。`content_client.cc` 因此移出目标文件。
- 已修：`./patch/netTrim.js` → `./patch/rule/netTrim.js`，补 registry 登记；验收给出固定错误码（`net::ERR_DISALLOWED_URL_SCHEME`）与探针页。
- 结论：前提不成立已重写（net-http 机制），QUIC 部分保留。

## 一、闭环目标

`net-http` 与 `http3-quic` 是两种机制：前者是运行期策略——客户端在 URL loader 工厂处拒绝 http(s)，请求以 `net::ERR_DISALLOWED_URL_SCHEME` 失败，编译产物不变；后者是 Tier C 补丁——上游没有 QUIC 编译开关（161 连 `ENABLE_QUIC` buildflag 都已删除），用 `patch/rule/netTrim.js` 从 `//net` 剔除 QUIC 源码。

## 二、核心设计与规范要求

1. `net-http` 运行期策略：http(s) 是内建 scheme，`AddAdditionalSchemes` 管不到它；客户端在 `ContentBrowserClient::WillCreateURLLoaderFactory` 里为 http(s) 的请求换上一个恒失败的 `network::mojom::URLLoaderFactory`（`factory_override`），fetch、XHR、子资源与导航一并得到 `net::ERR_DISALLOWED_URL_SCHEME`。`//net` 的 HTTP、HTTP2、DNS、缓存代码照常编译链接，省体积靠链接器死代码消除，不做编译期剥离。
2. BoringSSL 剔不掉：`//base` 无条件 public_deps boringssl（sha1 等原语），`base/rand_util.h` 直接 include openssl 头。剥离 HTTP/TLS 需大改 net/BUILD.gn 并处理 `//services/network`、`//content` 的深度耦合，记为长期项，不在本卡验收。
3. `http3-quic` 补丁：net/BUILD.gn 没有任何 QUIC 条件块，quic/ 目录源与 http_stream_pool 的 QUIC 尝试路径都在无条件 sources。规则：sources 条目 `remove` 后按 `web0_http3_quic` 条件块加回，调用点 `wrapGuard` 包 `#if !BUILDFLAG(WEB0_HTTP3_QUIC)`；引用点横跨 `//net` 与 `//services/network`，以符号 `QuicChromiumClientSession`、`QuicStreamFactory`、`HttpStreamPool::AttemptManager` 的引用清单位准逐个处理。
4. 依赖顺序：先做运行期 `net-http`（不改上游、收益是行为），再做 QUIC 补丁（改构建图、收益是体积）；两者都不碰 `//content` 的 DevTools HTTP 处理器。

## 三、测试

- 关 `net-http` 的构建运行本地页面：`app://` 加载与插件调用正常，`fetch("https://example.com")` 与顶层 https 导航都得到 `net::ERR_DISALLOWED_URL_SCHEME`。
- 关 `http3-quic`：二进制无 quic 符号，普通 https 页面走 TCP 回归通过。

## 四、相对参考路径

- `./engine/src/base/BUILD.gn`（`//third_party/boringssl` 的无条件依赖）
- `./engine/src/net/BUILD.gn`（`quic/`、`http/http_stream_pool_quic_attempt` 的无条件 sources）
- `./engine/src/net/quic/`（QUIC 实现目录）
- `./engine/src/content/public/browser/content_browser_client.h`（`WillCreateURLLoaderFactory`、`WillCreateURLLoaderRequestInterceptors`）
- `./engine/src/content/public/browser/url_loader_request_interceptor.h`（导航拦截器接口）
- `./engine/src/services/network/BUILD.gn`（网络服务侧对 QUIC 的引用）
- `./embed/client/browser_client.cc`（客户端现有的 loader factory 与导航 throttle）

## 五、验收标准与执行命令

- 关 `net-http` 的构建运行本地页面：`app://` 加载与插件调用正常，`fetch("https://example.com")` 与顶层 https 导航都得到 `net::ERR_DISALLOWED_URL_SCHEME`，页面不崩。
- 关 `http3-quic`：`nm -m .../web0 | rg -i 'quic'` 为空；普通 https 页面走 TCP 回归通过（在开 `net-http` 的另一构型里验）。
- 两档构型编译通过；`bun patch.js --check --root ./engine/src` 零漂移。
