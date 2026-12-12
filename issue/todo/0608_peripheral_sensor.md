# 0608 外设与传感器 patch/blinkDevice.js

目标包: patch
目标文件: ./patch/rule/blinkDevice.js, ./patch/lib/ruleRegistry.js
前置依赖: 0201

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）；设备实测一段需外接硬件（B 部分），编译与符号检查在本机。

- 前提核对：六个模块都在 `sub_modules`；`content/browser/BUILD.gn` 挂 `//device/bluetooth`、`//device/gamepad`、`//media/midi`、`//services/device/public/cpp/{hid,generic_sensor}`；USB 经 `//services/device` → `//services/device/usb`（没有 `//device/usb`）；`enable_compute_pressure` 是 `services/device/public/cpp/compute_pressure/buildflags.gni` 的 `declare_args`，映射已落地。
- 已修：`./patch/blinkDevice.js` → `./patch/rule/blinkDevice.js`，补 registry 登记。
- 已修：把「带设备的机器上逐个验证」标为可选；验收主体是 `gn desc` 的依赖消失、`nm` 无后端符号与两种构型链接通过。
- 结论：前提成立，路径与 USB 目标名已修。

## 一、闭环目标

`patch/rule/blinkDevice.js` 拆六个 Tier B 特性：`gamepad`、`bluetooth`、`usb`、`hid`、`midi`、`sensor`。每一个都是一个 Blink 模块加一个设备服务后端，上游把后端依赖无条件挂在 `//content/browser` 上，没有开关。

## 二、核心设计与规范要求

1. 统一手法与 0607 相同：`sub_modules` 过滤模块，IDL 清单同步删行，`content/browser/BUILD.gn` 里对应的后端依赖与 sources 段用 `wrapGuard` 包进 `web0_<特性>`，content 公开头仍引用的入口补最小空桩。
2. `gamepad`：`gamepad` 模块与 `//device/gamepad`。Linux 上靠 udev 枚举，`udev` 特性关着时找不到设备；这是运行结果，不写成特性依赖。
3. `bluetooth`：`bluetooth` 模块、`content/browser/bluetooth` 与 `//device/bluetooth`。Linux 后端由 `use_bluez` 决定，它要求 `use_dbus`，没开 `dbus` 时 API 存在但找不到适配器。
4. `usb`：WebUSB 与 Web Serial 共用 `//services/device/usb`（经 `//services/device:lib` 进图），并成一个特性，收走 `webusb`、`serial` 两个模块与 `content/browser/serial`。
5. `hid`：`hid` 模块与 `//services/device/public/cpp/hid`。
6. `midi`：`webmidi` 模块与 `//media/midi`。
7. `sensor`：通用传感器、方向与运动、唤醒锁、屏幕方向、电池、空闲检测、振动、触觉、设备姿态九个小模块并成一个特性，后端是 `//services/device` 的 generic_sensor 与 `content/browser` 各自的 context host。单个体量都很小，拆开只会增加预设的组合数。
8. 特性开关只翻 `args.gn`，补丁常驻；规则状态记 `engine/patch_state.json`。
9. `compute-pressure`（PressureObserver）是 Tier A：`enable_compute_pressure` 是 `declare_args`，上游在桌面默认 true。映射已落地（2026-12-08），经真实的 `gn gen` 与 `gn args --list` 核实；零补丁，与 `sensor` 并列只因为同属设备能力。

## 三、测试

- 关 `gamepad`：`navigator.getGamepads` 为 undefined；关 `bluetooth`：`navigator.bluetooth` 为 undefined，二进制无 `//device/bluetooth` 符号。
- 关 `usb`、`hid`、`midi`：`navigator.usb`、`navigator.serial`、`navigator.hid`、`navigator.requestMIDIAccess` 均不暴露。
- 关 `sensor`：`Accelerometer`、`screen.orientation`、`navigator.wakeLock`、`navigator.vibrate` 均不暴露，`DeviceOrientationEvent` 不再派发。
- 六特性的开关组合链接通过，`bun patch.js --check --root ./engine/src` 零漂移。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/modules/BUILD.gn`（`gamepad`、`bluetooth`、`webusb`、`serial`、`hid`、`webmidi`、`sensor` 条目）
- `./engine/src/content/browser/BUILD.gn`（`//device/bluetooth`、`//device/gamepad`、`//media/midi`、`//services/device/public/cpp/{hid,generic_sensor}`）
- `./engine/src/device/bluetooth/BUILD.gn`（Bluetooth 后端）
- `./engine/src/content/browser/bluetooth/advertisement_client.cc`（Bluetooth 入口）
- `./engine/src/content/browser/serial/serial_service.cc`（Serial 入口）
- `./engine/src/content/browser/wake_lock/wake_lock_context_host.cc`（sensor 组里的 wake lock）
- `./engine/src/content/browser/generic_sensor/frame_sensor_provider_proxy.cc`（传感器入口）
- `./engine/src/services/device/usb/`（USB 后端目录）
- `./engine/src/services/device/public/cpp/compute_pressure/buildflags.gni`（`enable_compute_pressure`）

## 五、验收标准与执行命令

- 关 `gamepad`：`navigator.getGamepads` 为 undefined；关 `bluetooth`：`navigator.bluetooth` 为 undefined，`nm -m .../web0 | rg 'device::Bluetooth'` 为空。
- 关 `usb`、`hid`、`midi`：`navigator.usb`、`navigator.serial`、`navigator.hid`、`navigator.requestMIDIAccess` 均不暴露。
- 关 `sensor`：`Accelerometer`、`screen.orientation`、`navigator.wakeLock`、`navigator.vibrate` 均不暴露，`DeviceOrientationEvent` 不再派发。
- 六特性的开关组合链接通过，`bun patch.js --check --root ./engine/src` 零漂移；真机/外接设备抽测为可选，Linux 的 udev/bluez 行为归 0802。
- `gnGen.test.js`：`compute-pressure` 关时参数为 false，开时为 true。
