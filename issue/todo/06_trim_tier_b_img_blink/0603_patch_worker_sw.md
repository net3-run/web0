# 0603 Service Worker 原子裁剪 patch/blinkWorker.js

目标包: patch
目标文件: ./patch/blinkWorker.js
前置依赖: 0201, 0401

## 一、闭环目标

`patch/blinkWorker.js` 把 `service-worker` 拆为原子开关，未启用时整套 Service Worker（离线路由、后台注册、SW 缓存与 devtools handler）不编译。SharedWorker 在 161 已随 Worker 体系收进 Blink core 的 workers 目录（modules 下已无对应目录），`shared-worker` 归 0705；特性表保留 `shared-worker`、`service-worker` 蕴含 `web-worker`。

## 二、核心设计与规范要求

1. modules 列表：`insertAfter` 在 `sub_modules` 后补 `-= [ ".../modules/service_worker" ]` 过滤，受 `blink_wv_service_worker` 控制（0602 同款规则形态）。
2. IDL：`idl_in_modules.gni` 里 ServiceWorkerGlobalScope / ServiceWorkerRegistration 的扩展 idl 分散在 background_fetch、background_sync、content_index、cookie_store、notifications 各段，`remove` 删行后统一收进开关。
3. modules 内部反向引用是主要牵连面，引用方清单以 rg `modules/service_worker/` 为准：background_fetch、background_sync、content_index、webusb、hid、payments 不在特性矩阵，随开关整裁；cache_storage、cookie_store、notifications 对应特性保留窗口侧 API，只把 SW global scope 与 registration 胶水类 `wrapGuard` 进条件；`modules_initializer.cc` 与 `exported/web_embedded_worker_impl.cc` 的引用点同样收进条件。
4. content 侧：`content/browser/BUILD.gn` 的 service_worker 源文件段（百余个文件）与 devtools 的 `service_worker_handler` 生成源整段 `wrapGuard`；`ServiceWorkerContext` 的磁盘注册表初始化随之消失。
5. cache_storage、cookie_store 的窗口侧 `caches` / `CookieStore` 归 0602；两卡规则落在同一批文件时按引擎顺序叠加执行。

## 三、测试

- 全关、`web-worker` 单开、`service-worker` 开三种构型：关闭构型下 `navigator.serviceWorker` 为 undefined、注册调用报错；开启构型 SW 注册与 fetch 拦截正常。
- 链接无未解析符号，`bun patch.js --check` 通过。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:147`
- `./engine/src/third_party/blink/renderer/bindings/idl_in_modules.gni:45`
- `./engine/src/third_party/blink/renderer/modules/cache_storage/cache_storage.cc:32`
- `./engine/src/third_party/blink/renderer/modules/webusb/usb.cc:34`
- `./engine/src/content/browser/BUILD.gn:918`
- `./engine/src/content/browser/BUILD.gn:2006`

## 五、验收标准与执行命令

- 三构型编译通过，SW 符号在关闭构型中消失；`bun patch.js --check --root ./engine/src` 零漂移。
