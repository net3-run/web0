# 2518 ModuleCache 读路径单份驻留，目录清理只跑一次

目标包: embed/client
目标文件: ./embed/client/host/module_cache.cc, ./embed/client/host/module_cache.h, ./embed/client/host/runtime_test.cc
前置依赖: 1901

## 一、闭环目标

命中 code cache 的热启动里，每个模块的缓存文件被整个读进一个 `std::string`，解析之后再整段拷贝进最终的缓冲：峰值内存是 payload 的两倍，多一次全量拷贝。缓存文件名的摘要每次取用都重算一遍构建键的 SHA1。目录清理挂在构造函数上，而 dev 热重启每次都重建 `ModuleCache`，连续五十次重载就是一百次全目录扫描。

## 二、核心设计与规范要求

1. `Take` 改成 `base::File` 打开、取长度、读定长的头到小缓冲解析，再按偏移把 payload 直接读进最终的缓冲，`BufferOwned` 的语义不变。
2. 构建键的摘要在构造函数算一次存成员。
3. 目录清理只在进程的第一个 `ModuleCache` 上投递，用进程级的一次性标记。
4. 顺手：`Encode` 与 `Decode` 是挂在生产类上的测试镜像，挪进测试。

## 三、测试

- `runtime_test.cc` 的 ModuleCache 用例不改一字通过，含双写原子、截断、异源头。
- 同一个 100 模块夹具热启动时这条路径的拷贝字节数写进实现记录：payload 拷贝归零，峰值字节减半。
- 连续 20 次重载只见一次清理。

## 四、相对参考路径

- ./embed/client/host/module_cache.cc:161
- ./embed/client/host/module_cache.cc:247
- ./embed/client/host/module_cache.cc:265
- ./engine/src/base/files/file.h:232

## 五、验收标准与执行命令

- `ninja -C engine/out/<构建键> web0:web0_host_runtime_test` 全绿，`./test.sh` 全绿。
