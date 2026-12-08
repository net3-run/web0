# 0602 存储与 IndexedDB 原子裁剪 patch/blinkStorage.js

目标包: patch
目标文件: ./patch/blinkStorage.js
前置依赖: 0201, 0401

## 一、闭环目标

`patch/blinkStorage.js` 把 `storage-indexeddb`、`storage-local`、`storage-cookie`、`storage-cache`、`storage-opfs` 拆为原子开关：未启用时从 Blink modules 静态列表、WebIDL 绑定清单与 content 桥接三处同步消失，不生成绑定也不链接后端。

## 二、核心设计与规范要求

1. `modules/BUILD.gn` 的 `sub_modules` 是静态列表，`allow_circular_includes_from` 直接引用整个列表，逐条 `remove` 行会牵连环引用声明；改用 `insertAfter` 在列表后补 GN 过滤 `sub_modules -= [...]`，受 `blink_wv_storage_*` 控制，五个存储各一条规则。模块映射：`storage-indexeddb`→indexeddb、`storage-local`→storage、`storage-cookie`→cookie_store、`storage-cache`→cache_storage、`storage-opfs`→file_system_access。
2. `bindings/idl_in_modules.gni` 的 `static_idl_files_in_modules` 是纯静态列表，`remove` 删对应 idl 行后统一收进开关，与 GN 过滤联动。
3. core 不反向 include 这些模块（rg 零命中），牵连在 modules 内部：indexeddb 被 storage_access 的 `StorageAccessHandle`、buckets 的 `storage_bucket.cc`、`modules_initializer.cc` 与 bindings 的 `v8_binding_for_modules.cc` include。storage_access、buckets 不在特性矩阵，其引用点随 `storage-indexeddb` 一并收进条件裁掉。
4. content 桥接：`content/browser/BUILD.gn` 的 public_deps 无条件含 `//content/browser/indexed_db`，包 `blink_wv_storage_indexeddb` 条件；其余存储的 content 后端以 rg 清单为准补同类规则。
5. `document.cookie` 基础通道在 core，不在本卡；`storage-cookie` 只裁 CookieStore API。WebSQL、AppCache 已在 161 上游删除，无残留可裁。

## 三、测试

- `preset-minimal` 仅开 `storage-local`：`localStorage` 可用，`indexedDB`、`caches`、`CookieStore`、OPFS 为 undefined；单开 `storage-indexeddb`：IDB 读写事务正常。
- 五开关抽样组合（全关、单开、preset-standard）编译过 WebIDL 生成与链接，`bun patch.js --check` 通过。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:56`
- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:76`
- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:82`
- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:104`
- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:113`
- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:151`
- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:222`
- `./engine/src/third_party/blink/renderer/bindings/idl_in_modules.gni:10`
- `./engine/src/third_party/blink/renderer/bindings/idl_in_modules.gni:382`
- `./engine/src/third_party/blink/renderer/bindings/idl_in_modules.gni:790`
- `./engine/src/content/browser/BUILD.gn:404`
- `./engine/src/third_party/blink/renderer/modules/buckets/storage_bucket.cc:21`
- `./engine/src/third_party/blink/renderer/modules/storage_access/global_storage_access_handle.h:15`
- `./engine/src/third_party/blink/renderer/bindings/modules/v8/v8_binding_for_modules.cc:51`

## 五、验收标准与执行命令

- 五特性任意组合通过 WebIDL 生成与链接；`bun patch.js --check --root ./engine/src` 零漂移。
