# 2504 权限词表的 C++ 与 Rust 交叉校验

目标包: embed/client, web0_core
目标文件: ./embed/client/policy.cc, ./embed/client/policy.h, ./embed/rust/core/src/policy.rs, ./embed/rust/core/src/ffi.rs, ./embed/client/config_test.cc
前置依赖: 0206, 1602

## 一、闭环目标

同一份权限词表在 C++ 与 Rust 各写一遍：`NameOf` 是 41 个 `blink::PermissionType` 分支的手写名字，`PERM_LI` 是 41 项的排序词表，两边没有任何交叉校验。漂移的后果是静默降级：C++ 多出的名字在 Rust 词表里查不到，只被 `*` 放行；少出的名字永远拒绝。配置写对了却不生效，编译器抓不到。每次跟随 Chromium 版本，`PermissionType` 都可能增删，这张表最容易单边漂移。

## 二、核心设计与规范要求

1. 词表只留 `policy.rs` 的 `PERM_LI` 一份。`web0_core` 暴露 `web0_policy_perm_count()` 与 `web0_policy_perm_name(index)`。
2. `NameOf` 的 switch 改成按 `blink::PermissionType` 取值的名字数组，下标越界即编译错误。
3. C++ 测试新增一致性用例：对每个 `blink::PermissionType`，`NameOf(type)` 非空且被 Rust 词表接受（带该名字的 `allow` 规则能编译）；Rust 词表的每个名字都能在 C++ 数组里找到。

## 三、测试

- 上述一致性用例放进 `web0_client_test`。开发时在测试里临时塞一个假名字，确认用例会失败，验完删掉。

## 四、相对参考路径

- ./embed/client/policy.cc:27
- ./embed/rust/core/src/policy.rs:38
- ./embed/rust/core/src/ffi.rs
- ./embed/client/config_test.cc

## 五、验收标准与执行命令

- `ninja -C engine/out/<构建键> web0:web0_client_test` 全绿，`./test.sh` 全绿。
- 之后每次升级内核，这个用例自动报出两边的出入。
