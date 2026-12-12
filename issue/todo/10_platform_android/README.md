# P10 Android 客户端

甄别（2026-12-12）：A 0 张、B 4 张（1001、1002、1003、1004）、C 0 张、D 0 张；Android 构建被上游限在 Linux 主机，四张都要 Linux 主机加设备/模拟器，其中 1001 的 `web0:app` 加 `load` 一段可在 macOS 上用 `web0_plugin_host_test` 先做。

本工期交付 Android（arm64-v8a 与 x86_64）客户端：`libclient.so` 加一个 Activity 的 Java 外壳，`ui::WindowAndroid` + `ui::ViewAndroid` 挂载、SurfaceControl 直连 Viz、单进程多线程（1001），外壳主线程的 Looper 附着、JNI 与生命周期（1002），`web0_apk` 组包与插件 `.so` 随包分发、16 KB 页对齐（1003），真机与模拟器的回归、插件端到端与基线（1004）。插件随 APK 整包分发，不运行期下载。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 1001 | [Android 视图宿主与单进程客户端](./1001_android_surface_host.md) | 0203, 0503 |
| 1002 | [Looper、JNI 与生命周期](./1002_android_jni_looper.md) | 1001 |
| 1003 | [APK 与插件打包](./1003_android_apk_plugin.md) | 0404, 1002 |
| 1004 | [Android 回归与基准](./1004_android_client_verify.md) | 1003, 0309 |
