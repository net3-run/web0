# 0404 资源 zstd 内嵌与 ext-res mmap 加载

目标包: embed, script
目标文件: ./embed/res/res_loader.h, ./embed/res/res_loader.cc, ./patch/resEmbed.js, ./embed/BUILD.gn
前置依赖: 0201, 0203

## 一、闭环目标

`.pak` 资源、V8 snapshot 与 ICU 数据双模式装载：默认 zstd 压缩内嵌进库，单二进制零外置文件；`ext-res` 特性改为外置 mmap 零拷贝。ICU 与 V8 snapshot 没有内存装载入口，内嵌路径必须落到 fd 或编译期数组。

## 二、核心设计与规范要求

1. pak 内嵌样板取自 headless：`HEADLESS_USE_EMBEDDED_RESOURCES` 下 `InitializeResourceBundle` 先 `InitSharedInstanceWithBuffer` 再紧跟 `AddDataPackFromBuffer`，两步必须连续完成；ResourceBundle 非线程安全，只能在启动单线程阶段调用。构建侧由 repack 汇总各组件 pak，`embedded_resource_pack_data` 用 embed_data.py 生成 C 数组。`patch/resEmbed.js` 以特征锚点把这套机制移植到 `//blink_webview`：只随启用特性打包必需 pak，未启 `devtools` 不含 devtools_resources。
2. ICU 没有内存加载 API，`base/i18n` 只暴露两种入口：数据编入二进制（`ICU_UTIL_DATA_STATIC`）或文件 fd 映射（`InitializeICUWithFileDescriptor`）。`icudtl.dat` 是否落盘由 `icu_use_data_file` 决定（mac 侧打包逻辑显式判它），headless 样板直接置 false 把数据烘进二进制。本卡同样写 `icu_use_data_file = false`；zstd 内嵌解压后走 memfd/临时文件的 fd 路径兜底，与 Android 从 APK assets 拿 fd 的用法同构。`icu_use_data_file` 的上游默认值在 third_party/icu（DEPS 仓库），同步后核实再收敛措辞。
3. V8 snapshot：`v8_use_external_startup_data = false` 时 mksnapshot 生成 snapshot.cc 编入二进制，产物不含 snapshot_blob.bin；上游默认 `!is_ios`，全平台显式写 false。
4. `embed/res/res_loader.cc` 启动时一次性 zstd 解压：pak 直接 `AddDataPackFromBuffer`；ICU 走 fd；snapshot 无运行期动作。解压失败以数值错误码终止启动，不静默回退外置文件。
5. `ext-res` 模式禁止内嵌数组：pak、snapshot_blob.bin、icudtl.dat 从配置路径直接 mmap；与 zstd 内嵌互斥，按特性二选一。
6. zstd 压缩在构建期由 `patch/resEmbed.js` 完成（生成头文件数组），运行期不解压 pak 到磁盘。

## 三、测试

- macOS 编默认内嵌模式，单二进制拷到空目录独立运行：页面渲染、V8 启动、Intl 功能正常，证明 pak/snapshot/ICU 全部自含。
- `ext-res` 模式下删掉任一外置资源文件应报数值错误码，补齐后恢复。

## 四、相对参考路径

- `./engine/src/headless/lib/headless_content_main_delegate.cc:123`
- `./engine/src/headless/lib/headless_content_main_delegate.cc:125`
- `./engine/src/headless/BUILD.gn:61`
- `./engine/src/headless/BUILD.gn:113`
- `./engine/src/build/args/headless.gn:31`
- `./engine/src/build/args/headless.gn:35`
- `./engine/src/base/i18n/icu_util.h:14`
- `./engine/src/base/i18n/icu_util.cc:394`
- `./engine/src/base/i18n/icu_util.cc:443`
- `./engine/src/v8/gni/v8.gni:339`
- `./engine/src/v8/BUILD.gn:3832`

## 五、验收标准与执行命令

- 单二进制客户端拷贝至 `/tmp` 空目录脱离任何外部 `.pak`/`.bin`/`.dat` 仍可正常渲染运行；`ext-res` 模式可正常 mmap 加载。`bun patch.js --check` 通过。
