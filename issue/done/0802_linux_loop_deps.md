# 0802 dbus、udev 与 gio 可选化

目标包: script
目标文件: ./script/lib/featureTable.js, ./script/gnGen.test.js
前置依赖: 0801

## 一、闭环目标

把 `dbus`、`udev`、`gio` 接成默认关闭的 Linux 原子特性，削减极简 Linux 产物的系统依赖；三个开关关掉后客户端的对应行为（主题跟随、设备枚举、字体、输入法）写清并逐一验证。

## 二、核心设计与规范要求

1. 特性接入：`dbus`、`udev`、`gio` 已经在 `script/lib/featureTable.js` 的 `FEATURE_LI` 里（Tier A，`card_li` 是 `0802`），缺的是 `arg_li`。本卡补三条：`dbus` → `{ name: 'use_dbus' }`，`udev` → `{ name: 'use_udev' }`，`gio` → `{ name: 'use_gio' }` 与 `{ name: 'use_gtk', off: false }`。三条都带 `no_os_li: ['mac', 'win', 'android', 'ios']`：`use_dbus`/`use_udev`/`use_gio` 在那些平台上本来就是 `false`（`build/config/features.gni:35`、`:37`、`:39`），写进去只是噪声；`use_gtk` 声明在 `build/config/linux/gtk/gtk.gni:9`，只有 Linux 导入它，写到别的目标上会被 `gn args --list` 判成未声明参数。
2. 关 `use_gio` 必然同时关 `use_gtk`：`ui/gtk/BUILD.gn:17` 是 `assert(use_gio, "GIO is required for building with GTK")`，而 `use_gtk` 在 Linux 默认真（`build/config/linux/gtk/gtk.gni:9`）。所以 `gio` 的 `off: false` 不是可选项；`ui/linux/BUILD.gn:102` 不挂 `//ui/gtk`，`LinuxUi` 回落 `FallbackLinuxUi`（`ui/linux/linux_ui_factory.cc:114`），系统默认字体与主题不走 GTK。
3. 关 `use_dbus`：`ui/linux` 的 `portal_settings` 源码集不编（`ui/linux/BUILD.gn:156`），客户端不再读 `org.freedesktop.portal.Settings`，NativeTheme 的系统配色与强调色跟随失效；`//content/browser` 少掉 `//dbus` 依赖（`content/browser/BUILD.gn:3576`）。字体匹配与渲染不受影响：走 fontconfig（`ui/gfx/linux/fontconfig_util.cc:44`），不经过 dbus。
4. 关 `use_udev`：`device/udev_linux` 不编（`device/udev_linux/BUILD.gn:8-10`），`//content/browser` 少掉对应依赖（`content/browser/BUILD.gn:3092`）；音频设备热插拔监视（`media/device_monitors/BUILD.gn:23`）与手柄枚举（`device/gamepad/BUILD.gn:112`）退化：已插设备仍可用，插拔不再被发现。
5. 输入法连锁：`gio` 关掉就同时关 `use_gtk`，GTK 提供的输入法上下文（`ui/gtk/gtk_ui.h:80`）不可用，X11 退到 `X11InputMethodContext`，它只处理死键与 compose 序列（`ui/ozone/platform/x11/x11_input_method_context.h:16-18`），中文输入法不可用；要中文输入就必须开 `gio`。这一条是行为结论，不是编译期依赖。
6. 依赖审计分三种，`ldd` 只对得上一种（2026-12-08 核实）：`//dbus` 是自己实现的库，非组件构建下 `component("dbus")` 就是静态库（`dbus/BUILD.gn:12`），`libdbus-1` 永远不会出现在 `ldd` 里，它的裁剪只体现在闭包与体积上；udev 经 pkg-config 链接系统库（`device/udev_linux/BUILD.gn:9`），`ldd` 能看到 `libudev`；gio 是运行期 `dlopen` 的（`ui/gtk/gtk_compat.cc:78`），要看运行期加载清单。审计口径按最终激活特性集判定，蕴含关系拉起的依赖算数。
7. 生成器只写 `arg_li`，不改别处：`no_os_li` 是现成机制（`script/lib/gnArg.js` 的 `lineLiOf`），不加「只在 Linux 输出」的新开关。

## 三、测试

- 生成面（本机可跑）：`bun script/gnGen.js --target aarch64-unknown-linux-gnu --features preset-minimal --dry-run --no-cc-wrapper` 的输出含 `use_udev = false`、`use_dbus = false`、`use_gio = false`、`use_gtk = false` 四行；`--target aarch64-apple-darwin` 的同一条命令里这四行都不出现。
- 单测：`script/gnGen.test.js` 加一条断言，两个目标各比一次（`linesOf` 现成）。
- 矩阵：`bun tool/featureMatrixCheck.js` 对 `dbus`/`udev`/`gio` 三项对账通过。
- Linux 主机（B 段）：三特性全关的产物按三种口径各审一遍——`gn path` 查不到 `content` 到 `//dbus`、`//device/udev_linux`、`//ui/gtk` 的路径；`ldd` 输出不含 `libudev`；`LD_DEBUG=libs` 启动一次，加载清单里没有 `libgio-2.0`。`--features preset-minimal,dbus,udev,gio` 重编后三项各自出现。
- Linux 主机（B 段）：开 `gio` 档测中文 IME（Fcitx5/IBus 经 GTK 输入法模块）可上屏；全关档确认启动、页面加载、resize 正常，仅主题跟随、热插拔与 IME 退化。

## 四、相对参考路径

- `./engine/src/build/config/features.gni:35`
- `./engine/src/build/config/features.gni:37`
- `./engine/src/build/config/features.gni:39`
- `./engine/src/build/config/linux/gtk/gtk.gni:9`
- `./engine/src/dbus/BUILD.gn:12`
- `./engine/src/device/udev_linux/BUILD.gn:8-10`
- `./engine/src/device/udev_linux/BUILD.gn:9`
- `./engine/src/ui/gtk/gtk_compat.cc:78`
- `./engine/src/ui/linux/BUILD.gn:102`
- `./engine/src/ui/linux/BUILD.gn:156`
- `./engine/src/ui/linux/linux_ui_factory.cc:114`
- `./engine/src/ui/gtk/BUILD.gn:17`
- `./engine/src/ui/gtk/gtk_ui.h:80`
- `engine/src/ui/ozone/platform/x11/x11_input_method_context.h:16-18`（161 才有的文件，160 上不存在；embed 未引用它）
- `./engine/src/ui/gfx/linux/fontconfig_util.cc:44`
- `./engine/src/net/BUILD.gn:2203`
- `./engine/src/device/gamepad/BUILD.gn:112`
- `./engine/src/media/device_monitors/BUILD.gn:23`
- `./engine/src/content/browser/BUILD.gn:3092`
- `./engine/src/content/browser/BUILD.gn:3576`
- `./script/lib/gnArg.js`

## 五、验收标准与执行命令

- 本机：`bun script/gnGen.js --target aarch64-unknown-linux-gnu --features preset-minimal --dry-run --no-cc-wrapper | grep -c '^use_\(dbus\|udev\|gio\|gtk\) = false$'` 输出 `4`；换成 `aarch64-apple-darwin` 输出 `0`。
- 本机：`bun test script/gnGen.test.js` 与 `bun tool/featureMatrixCheck.js` 全绿（后者 `errors 0`）。
- Linux 主机（人工/CI）：`preset-minimal`（x86_64 与 arm64）产物通过第 6 条的三种口径；IME、热插拔与主题跟随的降级行为与第二节一致。

### 甄别记录（2026-12-12）

- 分类 **A**：只改 `script/lib/featureTable.js` 与 `script/gnGen.test.js`，用 `gnGen.js --dry-run` 与 `bun test` 在本机验完；`ldd`、`LD_DEBUG`、IME 与热插拔是 Linux 主机上的 B 段。
- 前提核对：`dbus`/`udev`/`gio` 已在 `FEATURE_LI` 里（`script/lib/featureTable.js` 尾部三项，Tier A，`card_li: ['0802']`），`web0.gni` 也已经生成 `web0_dbus`/`web0_udev`/`web0_gio` 三个参数，缺的只是 `arg_li`——卡面「登记特性」的说法已过期，实际工作是补参数映射。
- 前提核对：三个上游行号错位已修：`content/browser/BUILD.gn` 的 `if (use_udev)` 在 `:3092`（原写 3091）、`if ((is_linux || is_chromeos) && use_dbus)` 在 `:3576`（原写 3575）；`net/BUILD.gn` 的 `if (use_gio)` 在 `:2203`（原写 2208，2208 那行是 `net_jni_headers`）；`features.gni:35/37/39` 依次是 udev/dbus/gio，与卡面列举的顺序不同。
- 前提核对：`gio` 关掉必须同时 `use_gtk = false`，卡面只写了「`ui/gtk` 无法编译」，没写要关哪个参数；已补 `{ name: 'use_gtk', off: false }` 与 `no_os_li`。`use_gtk` 只在 Linux 声明（`build/config/linux/gtk/gtk.gni:9`），写到 mac/win/android/ios 会被判成未声明参数，所以加 `no_os_li`，不是「只在 Linux 输出」的新机制。
- 修订：去掉「新增特性登记」；补 `script/gnGen.test.js` 到目标文件；验收拆成「本机四行 grep + bun test + 矩阵」与「Linux 主机的 ldd/LD_DEBUG/IME/热插拔」。
- 顺序：先补 `arg_li` 与单测（本机，分钟级），再在 Linux 主机上跑三种口径；IME 与热插拔的降级结论回填本卡。
