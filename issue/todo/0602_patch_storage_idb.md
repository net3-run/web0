# 0602 存储与 IndexedDB 原子裁剪 patch/blinkStorage.js

目标包: patch
目标文件: ./patch/rule/blinkStorage.js, ./patch/lib/ruleRegistry.js
前置依赖: 0201, 0401

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：改 Blink 模块清单、IDL 与 content 依赖，必须过 WebIDL 生成与链接。

- 前提核对：`modules/BUILD.gn` 的 `sub_modules` 是静态列表，`public_deps` 与 `allow_circular_includes_from` 都直接引用它；`bindings/idl_in_modules.gni` 的 `static_idl_files_in_modules` 是静态列表；indexeddb 被 `storage_access/global_storage_access_handle.h`、`buckets/storage_bucket.cc`、`modules_initializer.cc`、`bindings/modules/v8/v8_binding_for_modules.cc` 引用；`content/browser/BUILD.gn` 无条件 public_dep `//content/browser/indexed_db`。
- 已修：`./patch/blinkStorage.js` → `./patch/rule/blinkStorage.js`，补 registry 登记；规则 id 用 snake_case 前缀 `storage_`。
- 已修：删掉「其余存储的后端以 rg 清单为准」这种无边界说法，改为按 `content/browser/BUILD.gn` 的 `//content/browser/<x>` 依赖逐条定位，定位不到的存储只裁 Blink 侧并记录。
- 结论：前提成立，路径与边界已修。

## 一、闭环目标

`patch/rule/blinkStorage.js` 把 `storage-indexeddb`、`storage-local`、`storage-cookie`、`storage-cache`、`storage-opfs` 拆为原子开关：未启用时从 Blink modules 静态列表、WebIDL 绑定清单与 content 桥接三处同步消失，不生成绑定也不链接后端。

## 二、核心设计与规范要求

1. `modules/BUILD.gn` 的 `sub_modules` 是静态列表，`allow_circular_includes_from` 直接引用整个列表，逐条 `remove` 行会牵连环引用声明；改用 `insertAfter` 在列表后补 GN 过滤 `sub_modules -= [...]`，受 `web0_storage_*` 控制，五个存储各一条规则。模块映射：`storage-indexeddb`→indexeddb、`storage-local`→storage、`storage-cookie`→cookie_store、`storage-cache`→cache_storage、`storage-opfs`→file_system_access。
2. `bindings/idl_in_modules.gni` 的 `static_idl_files_in_modules` 是纯静态列表，`remove` 删对应 idl 行后统一收进开关，与 GN 过滤联动。
3. core 不反向 include 这些模块（rg 零命中），牵连在 modules 内部：indexeddb 被 storage_access 的 `StorageAccessHandle`、buckets 的 `storage_bucket.cc`、`modules_initializer.cc` 与 bindings 的 `v8_binding_for_modules.cc` include。storage_access、buckets 不在特性矩阵，其引用点随 `storage-indexeddb` 一并收进条件裁掉。
4. content 桥接：`content/browser/BUILD.gn` 的 public_deps 无条件含 `//content/browser/indexed_db`，包 `web0_storage_indexeddb` 条件；其余存储的 content 后端以 rg 清单为准补同类规则。
5. `document.cookie` 基础通道在 core，不在本卡；`storage-cookie` 只裁 CookieStore API。WebSQL、AppCache 已在 161 上游删除，无残留可裁。

## 三、测试

- `preset-minimal` 仅开 `storage-local`：`localStorage` 可用，`indexedDB`、`caches`、`CookieStore`、OPFS 为 undefined；单开 `storage-indexeddb`：IDB 读写事务正常。
- 五开关抽样组合（全关、单开、preset-standard）编译过 WebIDL 生成与链接，`bun patch.js --check` 通过。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/modules/BUILD.gn`（`sub_modules`、`public_deps = sub_modules`、`allow_circular_includes_from = sub_modules`）
- `./engine/src/third_party/blink/renderer/bindings/idl_in_modules.gni`（`static_idl_files_in_modules`）
- `./engine/src/content/browser/BUILD.gn`（`//content/browser/indexed_db` 与其余存储后端）
- `./engine/src/third_party/blink/renderer/modules/buckets/storage_bucket.cc`（`idb_factory.h`）
- `./engine/src/third_party/blink/renderer/modules/storage_access/global_storage_access_handle.h`（`idb_factory.h`）
- `./engine/src/third_party/blink/renderer/bindings/modules/v8/v8_binding_for_modules.cc`（indexeddb 绑定）
- `./engine/src/third_party/blink/renderer/modules/modules_initializer.cc`（`inspector_indexed_db_agent.h`）

## 五、验收标准与执行命令

- `preset-minimal` 仅开 `storage-local`：`localStorage` 可用，`indexedDB`、`caches`、`CookieStore`、OPFS 为 undefined；单开 `storage-indexeddb`：IDB 读写事务正常。
- 五开关抽样组合（全关、单开、preset-standard）编译过 WebIDL 生成与链接；`bun patch.js --check --root ./engine/src` 零漂移。
- `gn desc engine/out/<build_key> //content/browser:browser deps --all | rg 'indexed_db'` 在 `storage-indexeddb` 关时为空。
