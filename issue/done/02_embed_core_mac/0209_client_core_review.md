# 0209 客户端内核审查修订：开关解析、模块加载与判定层

目标包: embed, web0_cap, web0_policy, web0_site
目标文件: ./embed/client/config.cc, ./embed/client/host/module_loader.cc, ./embed/client/host/module_loader.h, ./embed/client/host/runtime.cc, ./embed/client/host/prewarm.cc, ./embed/client/renderer_client.cc, ./embed/rust/cap/src/ffi.rs, ./embed/rust/policy/src/lib.rs, ./embed/rust/policy/src/ffi.rs, ./embed/rust/site/src/ffi.rs, ./embed/rust/cap/README.md, ./embed/rust/policy/README.md
前置依赖: 0205, 0208, 1601, 1603, 0311

## 一、闭环目标

审查会话落在 embed/client 里不属于窗口与插件宿主的条目在本卡收口：`config.cc` 的开关解析不再误删位置参数，主脚本运行时的动态 `import()` 符合 ESM 语义；`embed/rust` 判定层的死代码与不一致的类型定义清掉；`embed/client` 一侧的文本辅助迁到 0311 建立的公共头。与 1307 在 `embed/client/config.cc` 有一处交叠（1307 的尺寸钳制与 SiteUrl 合并），先后由前置依赖表达：0209 在前，1307 落地时只动钳制常量与 SiteUrl 合并，不碰本卡的 `TakeSwitch`。窗口（window*、window_mgr、host_service_ui）与插件宿主（plugin_env、host_service 等）的条目分别在 1307 与 0311。

## 二、核心设计与规范要求

除注明外，位置按符号给出，落地时按符号找。

正确性：

1. `TakeSwitch` 误删位置参数：`embed/client/config.cc` 的 `TakeSwitch`。现状：CommandLine 取到的开关值（或从 argv 扫到的值）在 `arg_li` 里按值 `find` 再 `erase`——值与一个无关位置参数同文（包括空串）时误删后者；`--test` 写在启动脚本路径之前的值同样按值抹。`--` 终止符之后的 argv 已被跳过，这部分不用动。改法：一次带状态的扫描，见到开关连同它的值一起跳过，只抹开关与它的值；空串与顺序两种排布进测试。
2. 动态 `import()` 一个求值中的模块被直接拒绝：`embed/client/host/module_loader.cc` 的 `ImportAt`，对 `kEvaluating`/`kInstantiating` 状态的模块回 `Rejected(context, "the module is being evaluated: …")`，不符合 ESM——别的模块此时动态 import 它应当等到同一份完成结果。改法：求值开始时登记 {module, promise}，重复 import 挂到同一个 promise；求值完成后走已有的已求值分支。注意 `v8::Module` 同一实例不能重入 `Evaluate`，实现以「一次 Evaluate、多路等待」为准。

可延后（清理与规范，先修正确性两条）：

3. 公共头迁移（本卡侧）：`embed/plugin/v8_util.h` 由 0311 建立（本卡前置依赖已含 0311）。本卡迁移 embed/client 一侧的份：`renderer_client.cc` 的 `StringOf`（约 27 行）、`embed/client/host/runtime.cc` 的 `StringOf`（约 61 行）与 `TextOf`（约 42、48 行两个重载）、`module_loader.cc` 的 `TextOf`（约 27、33 行）。
4. `embed/client/host/runtime.cc` 的重复块：`StateError` 抛错块三份（约 1850、1878、1930 行一带，按 `StateError` 搜）合一；`Opened` 与 `PluginsLoaded` 只差成功分支的取值，抽公共流程。
5. `embed/rust/policy` 的 `perm_li`（src/lib.rs 约 92 行）只有 examples 与 tests 用：删除并同步 examples 与两份 README 的接口清单，或写明保留理由。
6. `embed/rust` 三个 crate 的 `ffi.rs` 各有一份跨 ABI 文本类型与转换：cap 与 site 名 `Text`（cap 约 14 行、site 约 27 行与 114 行），policy 名 `TextIn`（约 20 行）与 `text_of`（约 56 行），类型名与字段可见性仍不一致。`//web0` 下 crate 不能互相引用，cargo 工作区的成员通配也不接受没有 Cargo.toml 的共享目录（审查 D 组结论），抽不成共享模块；至少统一类型名与字段可见性，并在 README 写明这是既定的重复。
7. 魔法数字：`embed/client/host/prewarm.cc` 的 `base::Seconds(10)` 截止与 `base::Milliseconds(5)` 轮询提常量；`module_loader.cc` 的 `"web0:"`（约 168、206、246 行）与 `substr(5)`（约 210 行）提命名常量。

## 三、测试

- `TakeSwitch`：新增 client 侧单测目标（embed/client 的 config 单测，GN 目标随本卡登记）覆盖：空串位置参数不被误删；`--test` 在启动脚本路径之前；开关重复出现；无值的开关；开关值与一个位置参数同文。
- 动态 `import()`：真实 V8 的用例（顶层 await 期间第二个模块动态 import 它，断言等到同一完成结果）归 0310 的 `web0_plugin_v8_test`；本卡先以语法检查与现有用例守护。
- `embed/rust`：删 `perm_li` 后 `cargo nextest run -p web0_policy -p web0_cap -p web0_site` 全绿。

## 四、相对参考路径

- ./engine/src/v8/include/v8-module.h
- ./engine/src/v8/include/v8-script.h
- ./skill/rust.md
- ./skill/js.md

## 五、验收标准与执行命令

- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过，宿主测试全绿。
- 本卡新增的 client 单测目标构建并全绿：`bun script/build.js web0:<目标名>`。
- `cargo nextest run -p web0_policy -p web0_cap -p web0_site` 全绿。
- `./test.sh` 与 `./sh/clippy.sh` 全绿。

### 甄别记录

- 全部 7 条逐条核实成立：TakeSwitch 的按值 find+erase 与空串路径；ImportAt 的 `kEvaluating`/`kInstantiating` 拒绝；StringOf/TextOf 的份与位置（renderer_client.cc:27、runtime.cc:42/48/61、module_loader.cc:27/33）；StateError 三份（约 1850、1878、1930）；perm_li（lib.rs:92）；Text 与 TextIn 名字不一致；prewarm 与 module_loader 的魔法数字（含 `substr(5)`）。
- 改判：闭环目标原说「与本卡的目标文件不相交」不实——1307 也在 config.cc 上动钳制与 SiteUrl 合并，已改为交接说明（0209 在前）。
- 现状备注：embed/plugin/v8_util.h 目前不存在，0311 建立后本卡才迁移（依赖已含 0311）；embed/rust/policy 的错误文案与 ffi 侧改动已由审查会话在其工作树修过一部分，落地时以当前树为准重核第 5、6 条的引用清单。
- 无未核实条目。
