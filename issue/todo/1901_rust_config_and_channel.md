# 1901 将 config.cc 与 host_channel.cc 迁移至 Rust（embed/rust/core）

目标包: `embed/rust/core`, `embed/client`, `embed/plugin`, `crate/tool/cfg`, `embed/BUILD.gn`
目标文件: `embed/rust/core/src/config.rs`, `embed/rust/core/src/host_channel.rs`, `embed/rust/core/src/ffi.rs`, `embed/client/config.cc`, `embed/client/config.h`, `embed/plugin/host_channel.cc`, `embed/plugin/host_channel.h`, `embed/BUILD.gn`
前置依赖: 1801

## 一、闭环目标

`embed/client/config.cc`（424 行）负责启动参数、应用配置与入口 URL 解析，与 Rust 工具链 `crate/tool/cfg` 维护着两套重复的配置模型；`embed/plugin/host_channel.cc`（79 行）是纯消息体积校验与 `__web0Msg(...)` 帧封装逻辑，零 V8/Chromium 耦合。本卡将两者迁移至 `embed/rust/core`，消除双份解析实现与 C++ 字符串拼接样板，且启动期/消息期调用零热路径 FFI 损耗。

## 二、核心设计与规范要求

1. **配置模型单一事实源（`config.rs`）**
   - 将 `crate/tool/cfg` 中与运行时共享的清单结构、窗口默认项与路径校验抽为轻量无重依赖模块（或直接由 `embed/rust/core` 复用），替代 `embed/client/config.cc` 中手写的命令行与配置解析。
   - 通过单一 C FFI 入口 `web0_config_load(argc, argv, exe_path, out_config)` 返回解析后的只读不透明句柄或扁平 C 结构体；`embed/client/config.cc` 缩减为 <60 行的薄包装（仅负责调用 FFI 与转 `base::FilePath`/`GURL`）。
   - 不保留旧 C++ 解析路径，严禁静默回退默认值掩盖非法配置，解析失败直接返回明确错误字符串。
2. **宿主消息帧校验与编码迁至 Rust（`host_channel.rs`）**
   - 将 `embed/plugin/host_channel.cc` 的 `CheckHostMessage`（channel/payload 字节上限校验）与 `__web0Msg(channel, base64)` 脚本帧编码迁入 `embed/rust/core/src/host_channel.rs`。
   - 预计算精确输出容量一次分配完成（避免 `base::json::JsonWriter` + `base::Base64Encode` + `base::StrCat` 多次中间分配），暴露零拷贝切片写回或单次缓冲区 FFI。

## 三、测试

- 在 `embed/rust/core` 中补充 `config` 命令行/配置解析（含合法、缺项、越界与非法 URL 报错）与 `host_channel` 长度边界、转义和编码单测。
- 运行现有客户端启动与宿主消息通信集成测试，验证行为完全一致且无内存泄漏。

## 四、相对参考路径

- `embed/client/config.cc`
- `embed/client/config.h`
- `embed/plugin/host_channel.cc`
- `embed/plugin/host_channel.h`
- `crate/tool/cfg/src/manifest.rs`
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- `embed/client/config.cc` 净删 350+ 行，`embed/plugin/host_channel.cc` 缩减为薄 FFI 胶水或直接由 Rust 导出符号替代。
- 配置 schema 与 `crate/tool/cfg` 保持单一事实源。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
