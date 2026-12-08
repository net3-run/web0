# 1401 引擎库形态与 C 启动入口（dylib / static）

目标包: embed, web0-plugin-sys
目标文件: ./embed/include/web0_engine.h, ./embed/client/engine_entry.cc, ./embed/BUILD.gn
前置依赖: 0203, 0302

## 一、闭环目标

把客户端内核从单一独立可执行程序扩展为三种平等交付形态：可直接运行的可执行目标、供 `dylib` 模式复用的引擎共享库 `web0_engine`、供 `static` 模式编译期直连的完整静态归档 `web0_engine_static`，通过统一 C 启动入口 `web0_engine_run` 同时兼容动态加载插件与编译期静态注册插件，用户 Rust 插件代码一行不用改。

## 二、核心设计与规范要求

1. 导出 C99 头文件 `./embed/include/web0_engine.h`：
   - 定义启动参数 `web0_engine_cfg_t`：命令行 `argc/argv`、内嵌或外置 `client_json_ptr/len`、动态插件路径表，以及静态插件入口表 `static_plugin_li`（`{ const char* name; web0_pl_main_fn entry; }*` + `static_plugin_len`）。
   - 唯一启动入口 `int web0_engine_run(const web0_engine_cfg_t* cfg)`：完成 `ContentMainRunner`、单进程初始化、加载 `cfg->static_plugin_li`（直接调用内联 `web0_pl_main_fn`，免除 `base::LoadNativeLibrary`）以及按需动态加载外置插件，并跑至消息循环退出。
2. 静态模式插件注册无缝兼容（不改用户业务插件源码）：
   - 0303 的 `#[web0_plugin::plugin]` / `web0_plugin::plugin!` 在开启静态链接特性（`cfg(feature = "static-plugin")`）时，除原有逻辑外额外生成带模块名后缀的非冲突静态入口函数（如 `web0_pl_static_<插件名>`），供 `static` 模式下薄启动壳收集并传进 `static_plugin_li`。
3. `embed/BUILD.gn` 新增两类库目标（与原有可执行目标共享同一份 `//web0` 源码集）：
   - `shared_library("web0_engine")`：产出 `libweb0_engine.dylib` / `libweb0_engine.so` / `web0_engine.dll`（iOS 为 `web0_engine.framework`）及资源与 `web0_engine.h`。
   - `static_library("web0_engine_static")`：设置 `complete_static_lib = true`（`./engine/src/build/config/compiler/BUILD.gn:2493`、`./engine/src/build/config/BUILDCONFIG.gn:603`），将 `//content`、`//v8`、`//skia`、`//web0` 合并为自包含静态归档（或在存在体积上限平台生成拆分归档清单），并随产物输出平台所需的系统库与链接器标志清单 `link_flag.json`。
4. 二进制体积与符号隔离：`web0_engine` 仅导出 `web0_engine_run` 及版本探测符号；静态库模式允许最终可执行程序配合 LTO / `--gc-sections` / `-dead_strip` 做死代码消除。

## 三、测试

- 构建 `web0_engine`（dylib）与 `web0_engine_static`（static）目标成功。
- 编写最小 C/Rust 宿主页测试：分别通过动态加载示例插件与 `static_plugin_li` 静态注入同一示例插件启动并跑通 JS `import` 调用，验证返回值与退出码一致。

## 四、相对参考路径

- `./engine/src/build/config/BUILDCONFIG.gn:603`
- `./engine/src/build/config/compiler/BUILD.gn:2493`
- `./engine/src/base/native_library.h:73`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0_engine web0:web0_engine_static` 在 macOS 构建通过并跑通双模式启动测试。
