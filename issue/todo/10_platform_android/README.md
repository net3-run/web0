# P10 Android 客户端

本工期交付 Android（arm64-v8a 与 x86_64）客户端：`libclient.so` 加一个 Activity 的 Java 外壳，`ui::WindowAndroid` + `ui::ViewAndroid` 挂载、SurfaceControl 直连 Viz、单进程多线程（1001），外壳主线程的 Looper 附着、JNI 与生命周期（1002），`blink_client_apk` 组包与插件 `.so` 随包分发、16 KB 页对齐（1003），真机与模拟器的回归、插件端到端与基线（1004）。插件随 APK 整包分发，不运行期下载。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 1001 | [Android 视图宿主与单进程客户端](./1001_android_surface_host.md) | 0203, 0503 |
| 1002 | [Looper、JNI 与生命周期](./1002_android_jni_looper.md) | 1001 |
| 1003 | [APK 与插件打包](./1003_android_apk_plugin.md) | 0404, 1002 |
| 1004 | [Android 回归与基准](./1004_android_client_verify.md) | 1003, 0309 |
