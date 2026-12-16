# 2503 site 请求管线：Range 头不跨线程，64–256KB 段直读

目标包: embed/client, web0_core
目标文件: ./embed/client/site_loader.cc, ./embed/client/loader_support.cc, ./embed/rust/core/src/site.rs, ./embed/client/site_test.cc
前置依赖: 2009, 2301

## 一、闭环目标

每个 `app://` 请求跨线程时把整个 `request.headers` 拷进阻塞池任务，用途只是读一个 `Range` 头。2009 定了大于 256KB 流式，2301 定了不超过 64KB 同步直写，中间这一段（典型的 JS bundle、中型图片）仍是 Rust 全量读进堆、再逐块拷进管道，比 fd 直读多一次整块分配和一次同尺寸拷贝。本卡把 `Range` 留在调用线程取，把 64–256KB 段并入 fd 直读。

## 二、核心设计与规范要求

1. `SiteLoader::Start` 在当前线程 `headers.GetHeader("Range")`，只把 `std::optional<std::string>` 交给 `ReadOf`。多数请求没有 `Range`，零分配。
2. `web0_core` 的 `STREAM_MIN` 降到 64KB，与 `loader_support.cc` 的 `kSmallBodyMax` 对齐。`web0_core` 不能 include Chromium 的头：两处常量各写一次，互相用注释指向，Rust 侧把常量导出，由 C++ 测试比对相等。
3. 64–256KB 段返回的句柄走 `SendFile` 的 fd 直读，`Range`、`HEAD`、404、403、目录 301 的语义不变。
4. 不超过 64KB 的同步直写与大于 256KB 的流式不动。

## 三、测试

- `site_test.cc`：`Range`（两端、开区间、后缀、非法）、`HEAD`、404、403、目录 301 全过。新增 100KB 与 200KB 两个正文用例，断言响应与整读一致。
- 端到端：加载一个约 200KB 资源的页面正常。

## 四、相对参考路径

- ./embed/client/site_loader.cc:141
- ./embed/client/site_loader.cc:203
- ./embed/client/loader_support.cc:56
- ./embed/client/loader_support.cc:181
- ./embed/rust/core/src/site.rs:41
- ./embed/rust/core/src/site.rs:146

## 五、验收标准与执行命令

- `./test.sh` 全绿，C++ 测试目标全绿。
- 不带 `Range` 的请求跨线程零字符串拷贝；64–256KB 段每资源少一次整块分配与一次整块拷贝。
