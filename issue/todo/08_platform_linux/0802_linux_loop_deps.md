# 0802 dbus、udev 与 gio 可选化

目标包: script
目标文件: ./script/lib/featureTable.js
前置依赖: 0801

## 一、闭环目标

把 `dbus`、`udev`、`gio` 接成默认关闭的 Linux 原子特性，削减极简 Linux 产物的系统 `.so` 依赖；三个开关关掉后客户端的对应行为（主题跟随、设备枚举、字体、输入法）写清并逐一验证。

## 二、核心设计与规范要求

1. 特性接入：`script/lib/featureTable.js` 在 Linux 下登记 `dbus` → `use_dbus`、`udev` → `use_udev`、`gio` → `use_gio`（Tier A，默认全 `false`）。上游默认值在 Linux 上是 `true`（`features.gni:35`、`features.gni:37`、`features.gni:39`），所以生成的 `args.gn` 必须显式写 `false`，不能省略。
2. 关 `use_dbus`：`ui/linux` 的 `portal_settings` 源码集不编（`ui/linux/BUILD.gn:156`），客户端不再读 `org.freedesktop.portal.Settings`，NativeTheme 的系统配色与强调色跟随失效；`content/browser` 少掉 `//dbus` 依赖（`content/browser/BUILD.gn:3575`）。字体匹配与渲染不受影响：走 fontconfig（`fontconfig_util.cc:44`），不经过 dbus。
3. 关 `use_udev`：`device/udev_linux` 不编（`device/udev_linux/BUILD.gn:8-10`），`content/browser` 少掉对应依赖（`content/browser/BUILD.gn:3091`）；音频设备热插拔监视（`media/device_monitors/BUILD.gn:23`）与手柄枚举（`device/gamepad/BUILD.gn:112`）退化：已插设备仍可用，插拔不再被发现。
4. 关 `use_gio`：`ui/gtk` 无法编译（`ui/gtk/BUILD.gn:17` 的 `assert`），`LinuxUi` 回落 `FallbackLinuxUi`（`linux_ui_factory.cc:114`），系统默认字体设置与主题不走 GTK；`net` 不挂 gio 的代理解析（`net/BUILD.gn:2208`）。输入法连锁反应：GTK 提供的输入法上下文（`gtk_ui.h:80`）不可用，X11 退到 `X11InputMethodContext`，它只处理死键与 compose 序列（`x11_input_method_context.h:16-18`），中文输入法不可用；要中文输入就必须开 `gio`。
5. 依赖审计分三种，`ldd` 只对得上一种（2026-12-08 核实）：`//dbus` 是自己实现的库，非组件构建下 `component("dbus")` 就是静态库（`dbus/BUILD.gn:12`），`libdbus-1` 永远不会出现在 `ldd` 里，它的裁剪只体现在闭包与体积上；udev 经 pkg-config 链接系统库（`device/udev_linux/BUILD.gn:9`），`ldd` 能看到 `libudev`；gio 是运行期 `dlopen` 的（`ui/gtk/gtk_compat.cc:78`），要看运行期加载清单。审计口径按最终激活特性集判定，蕴含关系拉起的依赖算数。

## 三、测试

- `bun script/build.js --features preset-minimal` 产出的 `args.gn` 三条显式 `false`。
- 三特性全关的产物按三种口径各审一遍：`gn path` 查不到 `content` 到 `//dbus`、`//device/udev_linux`、`//ui/gtk` 的路径；`ldd` 输出不含 `libudev`；`LD_DEBUG=libs` 启动一次，加载清单里没有 `libgio-2.0`。`--features preset-minimal,dbus,udev,gio` 重编后三项各自出现。
- 开 `gio` 档测中文 IME（Fcitx5/IBus 经 GTK 输入法模块）可上屏；全关档确认启动、页面加载、resize 正常，仅主题跟随、热插拔与 IME 退化。
- `bun tool/featureMatrixCheck.js` 对 `dbus`/`udev`/`gio` 三项对账通过。

## 四、相对参考路径

- `./engine/src/build/config/features.gni:35`
- `./engine/src/build/config/features.gni:37`
- `./engine/src/build/config/features.gni:39`
- `./engine/src/dbus/BUILD.gn:12`
- `./engine/src/device/udev_linux/BUILD.gn:9`
- `./engine/src/ui/gtk/gtk_compat.cc:78`
- `./engine/src/ui/linux/BUILD.gn:156`
- `./engine/src/ui/linux/linux_ui_factory.cc:114`
- `./engine/src/ui/gtk/BUILD.gn:17`
- `./engine/src/ui/gtk/gtk_ui.h:80`
- `./engine/src/ui/ozone/platform/x11/x11_input_method_context.h:16-18`
- `./engine/src/ui/gfx/linux/fontconfig_util.cc:44`
- `./engine/src/net/BUILD.gn:2208`
- `./engine/src/net/proxy_resolution/proxy_config_service_linux.cc:244`
- `./engine/src/device/udev_linux/BUILD.gn:8-10`
- `./engine/src/device/gamepad/BUILD.gn:112`
- `./engine/src/media/device_monitors/BUILD.gn:23`
- `./engine/src/content/browser/BUILD.gn:3091`
- `./engine/src/content/browser/BUILD.gn:3575`

## 五、验收标准与执行命令

- `preset-minimal`（Linux x86_64 与 arm64）产物通过第 5 条的三种口径，IME、热插拔与主题跟随的降级行为与第二节一致；`bun tool/featureMatrixCheck.js` 三项 errors 0。
