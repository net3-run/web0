# 0701 网络栈裁剪 net-http 与 http3-quic

目标包: patch, embed
目标文件: ./patch/netTrim.js, ./embed/client/browser_client.cc, ./embed/client/content_client.cc
前置依赖: 0205, 0403

## 一、闭环目标

`net-http` 与 `http3-quic` 是两种机制：前者是运行期策略——客户端只注册 `app://`，http(s) 请求直接失败，编译产物不变；后者是 Tier C 补丁——上游没有 QUIC 编译开关（161 连 `ENABLE_QUIC` buildflag 都已删除），用 `patch/netTrim.js` 从 `//net` 剔除 QUIC 源码。

## 二、核心设计与规范要求

1. `net-http` 运行期策略：客户端的 `ContentClient::AddAdditionalSchemes` 只登记 `app://`（0205 的协议工厂）；不创建 http(s) 的 URLLoaderFactory，fetch/XHR 到 http(s) 返回 `ERR_DISALLOWED_URL_SCHEME` 类错误。`//net` 的 HTTP、HTTP2、DNS、缓存代码照常编译链接，省体积靠链接器死代码消除，不做编译期剥离。
2. BoringSSL 剔不掉：`//base` 无条件 public_deps boringssl（sha1 等原语），`base/rand_util.h` 直接 include openssl 头。剥离 HTTP/TLS 需大改 net/BUILD.gn 并处理 `//services/network`、`//content` 的深度耦合，记为长期项，不在本卡验收。
3. `http3-quic` 补丁：net/BUILD.gn 没有任何 QUIC 条件块，quic/ 目录源与 http_stream_pool 的 QUIC 尝试路径都在无条件 sources。规则：sources 条目 `remove` 后按 `web0_http3_quic` 条件块加回，调用点 `wrapGuard` 包 `#if !BUILDFLAG(WEB0_HTTP3_QUIC)`；引用点横跨 `//net` 与 `//services/network`，以 rg `quic` 清单为准逐个处理。

## 三、测试

- 关 `net-http` 的构建运行本地页面：`app://` 加载与插件调用正常，`fetch("https://example.com")` 返回拒绝错误。
- 关 `http3-quic`：二进制无 quic 符号，普通 https 页面走 TCP 回归通过。

## 四、相对参考路径

- `./engine/src/base/BUILD.gn:1670`
- `./engine/src/net/BUILD.gn:96`
- `./engine/src/net/BUILD.gn:876`
- `./engine/src/net/BUILD.gn:1024`

## 五、验收标准与执行命令

- 两档构型编译通过；关 quic 档无 QUIC 符号，关 net-http 档运行期行为符合第一节；`bun patch.js --check --root ./engine/src` 零漂移。
