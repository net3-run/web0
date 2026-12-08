# 1002 Looper、JNI 与生命周期

目标包: embed
目标文件: ./embed/platform/android/jni_bridge.h, ./embed/platform/android/jni_bridge.cc
前置依赖: 1001

## 一、闭环目标

把 Chromium 的 UI 任务派发附着到客户端 Java 外壳的主线程 `Looper`，理清 Android 与桌面初始化时序的差异，用 `jni_zero` 生成最小 JNI 胶水，打通多点触控、软键盘、返回键与 Activity 生命周期。

## 二、核心设计与规范要求

1. Looper 附着是上游原生设计：Android 的 UI 泵是 `MessagePumpAndroid`，`Run()` 直接 `NOTREACHED()`（`message_pump_android.cc:558`），`Attach(delegate)` 在当前线程建好 `RunLoop` 并 `BeforeRun` 后把控制权交回 Looper（`:562`），任务经注册到 Looper 的 delayed 与 non-delayed 两个 eventfd 驱动（Quit 里成对读空，`:584-588`）。客户端的 Java 外壳主线程持有 Looper，不进入 `Run()`；0202 已定客户端自己拥有消息循环、不换泵，Android 的形态就是外壳主线程加 `MessagePumpAndroid::Attach`。
2. 初始化时序与桌面不同：桌面 `BrowserMainRunner::Initialize()` 返回时 startup tasks 已同步跑完；Android 与 iOS 强制把 `InterceptMainMessageLoopRun` 塞进 startup tasks（`browser_main_loop.cc:1004-1018`），Android 再 `StartRunningTasksAsync()` 异步推进（`:1021`），桌面才是 `:1023` 的同步路径。`SynchronouslyFlushStartupTasks`（`:1055`）是 Android 专用的对齐手段。客户端要么在 Activity 就绪后调它对齐桌面语义，要么把引擎 ready 作为事件暴露给外壳，二选一并写进 JNI 契约。
3. 进程初始化与 JNI：外壳的 `Application` 里先 `ContextUtils.initApplicationContext`（`ContextUtils.java:78`），`JNI_OnLoad` 里 `base::android::InitVM`（`jni_onload.cc:12`）；content 侧 `LibraryLoaded(PROCESS_BROWSER)` 提前初始化 ICU 并注册 scheme（`library_loader_hooks.cc:19`）。JNI 胶水由 jni_zero 从 Java 侧的 `@NativeMethods` 生成（crwebview 的样板见 `../git/crwebview/BUILD.gn:10` 与 `:33` 的 `generate_jni`），`srcjar_deps` 接进 1001 的 `shared_library`；不复制 `android.webkit` API 壳。
4. 生命周期：`onPause` 释放 Viz 在途帧并停合成，`onResume` 恢复；返回键经 `EventForwarder` 的 KeyEvent 链交给 WebContents；软键盘经 `InputConnection`。

## 三、测试

- arm64 模拟器与真机验证双指缩放、惯性滚动、中文软键盘输入与前后台切换恢复；断言启动任务 flush 后即可建 `WebContents`。

## 四、相对参考路径

- `./engine/src/base/message_loop/message_pump_android.cc:558`
- `./engine/src/base/message_loop/message_pump_android.cc:562`
- `./engine/src/content/browser/browser_main_loop.cc:1008`
- `./engine/src/content/browser/browser_main_loop.cc:1021`
- `./engine/src/content/browser/browser_main_loop.cc:1055`
- `./engine/src/base/android/java/src/org/chromium/base/ContextUtils.java:78`
- `./engine/src/base/android/jni_onload.cc:12`
- `./engine/src/content/app/android/library_loader_hooks.cc:19`
- `../git/crwebview/BUILD.gn:10`
- `../git/crwebview/BUILD.gn:33`

## 五、验收标准与执行命令

- 触控、IME 与生命周期切换测试在 Android arm64 模拟器与真机全部通过；本卡零补丁，`bun patch.js --check` 通过。
