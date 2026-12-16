# 2517 ModuleLoader 导入路径去重复解析与零拷贝查表

目标包: embed/client
目标文件: ./embed/client/host/module_loader.cc, ./embed/client/host/module_loader.h, ./embed/client/host/runtime_test.cc, ./embed/plugin/v8_util.h
前置依赖: 1808, 2102

## 一、闭环目标

每条 import 边在每次进程启动与每次 dev 热重启时都要重放一遍，模块表随 run 重建。今天一条边要付两次 `Utf8Value`（specifier 与 referrer 各一次堆缓冲）、对同一个 referrer 的整段 `GURL` 重新解析、两次 `url::Origin::Create`（`ResolveUrl` 一次，`Load` 或 `Precheck` 再一次），命中表项时还先把 `url.spec()` 整串拷贝成 `std::string` 再查。100 个模块、150 条边的应用，一次启动在这条路径上约九百次堆分配、三百次 URL 解析。1901 的 code cache 只省了编译，这一段原样保留。

## 二、核心设计与规范要求

1. 站点判定不再走 `url::Origin::Create` 加 `Site::IsOrigin`：`app` 已注册为标准 scheme，直接判断 URL 合法、scheme 是 `app`、host 是 `localhost`、没有端口，与 `embed/client/site.cc` 里的判定等价。`ResolveUrl`、`Load`、`Precheck` 三处同一份。
2. `Load` 先用 `url.spec()` 的视图查表，命中直接返回；只在未命中、要插入时才构造 key。
3. `ResolveUrl` 的 referrer 不重新解析成 `GURL`：模块表里已有它的 URL，取表里那一份。
4. `LoadBuiltin`：`ModuleOfUrl` 增加返回视图的形态（名字区间就在 spec 里），合成模块的 key 只在首次创建时拼一次。
5. 顺手：`module_loader.cc` 局部的 `TextOf` 与 `v8_util.h` 的同名工具重复，留一份。

## 三、测试

- `runtime_test.cc` 的全部 loader 用例不改一字通过。
- 同一个 100 模块夹具一次启动的分配次数与 URL 解析次数写进实现记录，目标是这条路径下降一半以上；冷、热启动的 P50 不回退。

## 四、相对参考路径

- ./embed/client/host/module_loader.cc:186
- ./embed/client/host/module_loader.cc:224
- ./embed/client/host/module_loader.cc:390
- ./embed/client/site.cc:122
- ./embed/plugin/v8_util.h:43

## 五、验收标准与执行命令

- `ninja -C engine/out/<构建键> web0:web0_host_runtime_test` 全绿，`./test.sh` 全绿。
- 分配与解析次数的对比写进实现记录。
