# 1002 Looper、JNI 与生命周期

目标包: embed
目标文件: ./embed/platform/android/jni_bridge.h, ./embed/platform/android/jni_bridge.cc
前置依赖: 1001

## 一、闭环目标

把 Chromium 的 UI 任务派发附着到客户端 Java 外壳的主线程 `Looper`，理清 Android 初始化时序与桌面的差异，用 `jni_zero` 生成最小 JNI 胶水，打通多点触控、软键盘、返回键与 Activity 生命周期。

## 二、核心设计与规范要求

1. Looper 附着是上游原生设计：Android 的 UI 泵是 `MessagePumpAndroid`，`Run()` 直接 `NOTREACHED()`（`base/message_loop/message_pump_android.cc:558`），`Attach(delegate)` 在当前线程建好 `RunLoop` 并 `BeforeRun` 后把控制权交回 Looper（`:562`），任务经注册到 Looper 的 delayed 与 non-delayed 两个 eventfd 驱动（`Quit` 里成对读空，`:586`、`:588`）。外壳主线程持有 Looper，不进入 `Run()`；0202 已定客户端自己拥有消息循环、不换泵，Android 的形态就是外壳主线程加 `MessagePumpAndroid::Attach`。
2. 初始化时序与桌面不同：桌面 `BrowserMainRunner::Initialize()` 返回时 startup tasks 已同步跑完；Android 与 iOS 都把 `InterceptMainMessageLoopRun` 强制塞进 startup tasks（`content/browser/browser_main_loop.cc:1008`），但只有 Android 用 `StartRunningTasksAsync()` 异步推进（`:1021`）；iOS 与桌面走 `:1023` 的 `RunAllTasksNow(false)`。`SynchronouslyFlushStartupTasks`（`:1055`）只在 Android 编入，是本卡的对齐手段：Activity 就绪后调它，把「引擎 ready」对齐到桌面语义，作为 JNI 契约写进 `client_shell` 的头文件；不另做一套事件回调。
3. 进程初始化与 JNI：外壳的 `Application` 里先 `ContextUtils.initApplicationContext`（`base/android/java/src/org/chromium/base/ContextUtils.java:78`），`JNI_OnLoad` 里 `base::android::InitVM`（`base/android/jni_onload.cc:12`）；content 侧 `LibraryLoaded(PROCESS_BROWSER)` 提前初始化 ICU 并注册 scheme（`content/app/android/library_loader_hooks.cc:19`）。JNI 胶水由 jni_zero 从 Java 侧的 `@NativeMethods` 生成（样板 `../git/crwebview/BUILD.gn:33` 的 `generate_jni`，`:10` 是 jni_zero 的 import），`srcjar_deps` 接进 1001 的 `shared_library`；不复制 `android.webkit` API 壳。
4. 生命周期：`WindowAndroid` 的 `onActivityStopped()`/`onActivityStarted()` 是 `protected`（`ui/android/java/src/org/chromium/ui/base/WindowAndroid.java:957`、`:967`），外壳用它的子类在 `onPause`/`onResume` 里各调一次；native 侧只转发（`ui/android/window_android.cc:226`、`:230`），`RenderWidgetHostViewAndroid` 随后改可见性（`content/browser/renderer_host/render_widget_host_view_android.cc:3443`、`:3450`）。返回键经 `EventForwarder` 的 KeyEvent 链交给 `WebContents`；软键盘经 `InputConnection`。
5. 多点触控与滚动全是上游链路：`ViewAndroid` 的 `EventForwarder`（`ui/android/view_android.h:141`）把 MotionEvent 交给 RWHV，客户端不写手势识别；本卡只验双指缩放、惯性滚动与前后台恢复。
6. 零补丁：本卡与 1001 都不新增 `patch/rule/*.js`，`bun patch.js --check` 保持全绿。

## 三、测试

- Linux 主机（B 段）：编过即验，`bun patch.js --check` 零漂移。
- arm64 真机与模拟器（B 段）：双指缩放、惯性滚动、中文软键盘输入、返回键、前后台切换恢复；断言 startup tasks flush 之后 `WebContents` 能建、能加载。

## 四、相对参考路径

- `./engine/src/base/message_loop/message_pump_android.cc:558`
- `./engine/src/base/message_loop/message_pump_android.cc:562`
- `./engine/src/base/message_loop/message_pump_android.cc:586`
- `./engine/src/base/message_loop/message_pump_android.cc:588`
- `./engine/src/content/browser/browser_main_loop.cc:1008`
- `./engine/src/content/browser/browser_main_loop.cc:1021`
- `./engine/src/content/browser/browser_main_loop.cc:1023`
- `./engine/src/content/browser/browser_main_loop.cc:1055`
- `./engine/src/base/android/java/src/org/chromium/base/ContextUtils.java:78`
- `./engine/src/base/android/jni_onload.cc:12`
- `./engine/src/content/app/android/library_loader_hooks.cc:19`
- `./engine/src/ui/android/java/src/org/chromium/ui/base/WindowAndroid.java:957`
- `./engine/src/ui/android/java/src/org/chromium/ui/base/WindowAndroid.java:967`
- `./engine/src/ui/android/window_android.cc:226`
- `./engine/src/ui/android/window_android.cc:230`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_android.cc:3443`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_android.cc:3450`
- `./engine/src/ui/android/view_android.h:141`
- `../git/crwebview/BUILD.gn:10`
- `../git/crwebview/BUILD.gn:33`

## 五、验收标准与执行命令

- 本机（macOS）没有 A 段：Android 目标只能在 Linux 主机上 `gn gen`（`build/config/BUILDCONFIG.gn:263`），本机连 `gn gen` 都不过。
- Linux 主机：`engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:libclient` 编通；`bun patch.js --check` 零漂移。
- 设备/模拟器（人工）：触控、IME、返回键与生命周期切换全过。

### 甄别记录（2026-12-12）

- 分类 **B**：Looper、JNI 与生命周期都只能在 Android 设备/模拟器上验，Android 构建又只能在 Linux 主机上做；没有 A 段。
- 前提核对：卡面写「Android 与 iOS 一样异步推进 startup tasks」，与本版源码不符——`:1021` 的 `StartRunningTasksAsync()` 只在 `IS_ANDROID` 分支里，iOS 与桌面走 `:1023` 的 `RunAllTasksNow(false)`；只有「把 `InterceptMainMessageLoopRun` 塞进 startup tasks」（`:1008`）是 Android 与 iOS 共有。已改，并把 `SynchronouslyFlushStartupTasks`（`:1055`，仅 Android 编入）定为对齐手段。
- 前提核对：卡面写「`onPause` 释放 Viz 在途帧并停合成」，实际 `WindowAndroid.onActivityStopped/onActivityStarted` 是 `protected`（`WindowAndroid.java:957`、`:967`），native 只转发（`window_android.cc:226`、`:230`），后续可见性由 `RenderWidgetHostViewAndroid` 处理（`:3443`、`:3450`）；外壳要用 `WindowAndroid` 子类才调得到，已写进第 4 条。
- 前提核对：`MessagePumpAndroid::Quit` 的两次读在 `:586` 与 `:588`（原写 `:584-588`，范围过大）；`browser_main_loop.cc` 补上 `:1023` 的同步分支，卡面原来只写了 `:1008` 与 `:1021`。
- 前提核对：`../git/crwebview/BUILD.gn:10` 是 `jni_zero.gni` 的 import，`:33` 才是 `generate_jni` 的样板，卡面原写「`:10` 与 `:33` 的 generate_jni」不准确，已改。
- 修订：验收拆「Linux 主机编过 + `patch.js --check`」与「设备/模拟器人工」；删掉「本机可编」的暗示。
- 顺序：随 1001 的 `libclient.so` 一起在 Linux 主机上编过，再做设备上的触控、IME、生命周期；`SynchronouslyFlushStartupTasks` 的调用点与 1001 的唯一窗口建立顺序一起定。
