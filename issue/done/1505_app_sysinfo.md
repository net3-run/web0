# 1505 参考应用 sysinfo：系统信息面板与 `sysinfo` 插件

目标包: web0_app_sysinfo
目标文件: ./app/sysinfo/Cargo.toml, ./app/sysinfo/web0.nt, ./app/sysinfo/src/lib.rs, ./app/sysinfo/src/error.rs, ./app/sysinfo/src/sampler.rs, ./app/sysinfo/src/bind.rs, ./app/sysinfo/tests/sampler.rs, ./app/sysinfo/ui/index.html, ./app/sysinfo/ui/main.js, ./app/sysinfo/ui/source.js, ./app/sysinfo/ui/mock.js, ./app/sysinfo/ui/panel.js, ./app/sysinfo/ui/panel.css, ./app/sysinfo/ui/format.js, ./app/sysinfo/asset/logo.svg, ./app/sysinfo/test/main.nt, ./app/sysinfo/README.mdt, ./app/sysinfo/i18n/zh/README.md, ./crate/tool/cfg/tests/manifest.rs
前置依赖: 0303, 0306

## 一、闭环目标

一个真实的跨平台应用：打开就是一块系统信息面板，CPU 每核占用、内存与交换、磁盘与读写速率、网络吞吐、进程表、系统与内核版本、开机时长，有传感器的平台再加温度与风扇。数据每秒刷新，点表头排序，输入关键字过滤，点一行看进程详情。它是 web0 的参考应用：插件 SDK 的同步直调、带参调用、异步与零拷贝都在它身上用到，10 个目标都出图（1506），新功能先在它上面验收。

## 二、核心设计与规范要求

1. 应用目录就是一个包：`web0_app_sysinfo`，`cdylib` 加 `rlib`，旁边是清单 `web0.nt`、页面 `ui/`、图标 `asset/logo.svg`、视觉脚本 `test/`。插件只有一个，页面以 `import ... from 'web0:sysinfo'` 用它。
2. 采样与绑定分开。`sampler.rs` 持有 `sysinfo` 的系统、磁盘、网卡与传感器并记下采样间隔；两次读数之差由 `sysinfo` 自己记，速率、内存、进程表的排序与过滤是不依赖主机的纯函数，测试喂的是数字。它不依赖 SDK。`bind.rs` 把采样结果转成 SDK 的值与零拷贝缓冲，经过程序宏导出（0303、0305）。
3. `sysinfo` 按目标裁特性，写在 `Cargo.toml` 的目标依赖表里：`default-features = false`，各平台开 `system`、`disk`、`network`，桌面另开 `component`；Android 与 iOS 没有 `component`，所以没有温度。`multithread` 不开：采样按三类顺序刷新，一秒一次用不上 rayon。平台上取不到的列表接口照样有，回来是空的，名字列在 `unavailable_li()` 里，页面在那个位置写「此平台不提供」。`sysinfo` 0.40 不读风扇，所以风扇在哪个平台都是这一句。
4. 页面看到的接口，约定写在 `ui/mock.js` 的开头，`bind.rs` 照它实现：
   - 同步：`info()` 给系统名、内核版本、主机名、架构、开机时间、CPU 型号与核数；`all()` 给一轮读数（每核占用、总占用、负载、内存、交换、磁盘、网卡、温度、风扇、进程数），其中每核占用是零拷贝缓冲；`cpu()`、`memory()`、`net_li()`、`temperature_li()`、`fan_li()` 各给 `all()` 的一块。
   - 带参数：`process_li(sort, filter)` 给进程表，`process_detail(pid)` 给表格放不下的那一行。
   - 异步：`watch(kind, ms, callback)` 每隔 `ms` 毫秒推一次取数函数 `kind` 的结果，插件在阻塞线程池里采样，结果经异步任务回到 JS 线程（0306）；`unwatch(id)` 停。
5. 页面是纯 JS 的 ESM，不打包、不用框架：占用曲线画在 canvas 上，其余是 DOM，骨架建一次，之后原地更新，来的去的列表按名字对位。页面在没有 `web0:sysinfo` 的普通浏览器里改用假数据源 `ui/mock.js`，界面开发与视觉测试不必等客户端；宽窗口撑满、进程表在卡片内滚动，窄窗口上下堆叠。
6. 清单只写必要的：`name`、`id`、`version`、`logo`、`window: 1280x800`、`plugin_li: [sysinfo]`，其余取默认；`web0_cfg` 的测试读这份清单，十个目标都过校验。

## 三、测试

- `sampler`（`tests/sampler.rs`）：喂假读数，速率算得对，间隔为 0 时给零不出除零；内存的总量、可用、已用三者自洽，可用多于总量时已用为 0；进程按四列排序、按名称或 PID 过滤，不分大小写，跨一个两字节的字符也找得到；再读两次真实主机，只断言形状：每核占用在 0 到 1、内存相加吻合、进程表按内存降序且不超过上限、表里第一行的详情是同一个进程。
- 绑定（0303 落地后，用 SDK 的假宿主）：每核占用以零拷贝缓冲到页面；`watch` 的回调在采样间隔后收到一次推送，`unwatch` 后不再收。
- 端到端（1504）：离屏启动 `app/sysinfo`，等 `.proc-table` 的第一行出现后截图；`eval` 读 `info().arch` 等于目标架构；点一行等 `.detail` 出现再截一张。
- 10 个目标各出一张图（1506）。

## 四、相对参考路径

- ./skill/rust.md
- ./crate/sdk/plugin/i18n/zh/README.md
- https://docs.rs/sysinfo

## 五、验收标准与执行命令

- `cargo test -p web0_app_sysinfo` 全绿，`./sh/clippy.sh` 零警告；宿主加载插件后（0302）页面每秒刷新。

进度（2026-12-08 开工；0303、0305、0306、0205 归档后补齐）：

- 已落地：`sampler.rs`、`error.rs`、`bind.rs`、`tests/sampler.rs`、`tests/bind.rs`、`ui/` 七个文件、`web0.nt`、`asset/logo.svg`、`test/main.nt`、README 两份；`web0_cfg` 加了读这份清单的测试。
- 已验证：`tests/sampler.rs` 的 5 个用例全过（当时记录），clippy 零警告；六个桌面目标（`aarch64`/`x86_64` × `apple-darwin`、`pc-windows-msvc`、`unknown-linux`，其中 Linux arm64 用的是已装的 `musl` 目标）`cargo check --all-targets` 通过。页面用假数据源在 Chrome 里核对过：1280×800 撑满、800 宽堆叠、`?absent=` 模拟手机平台、经 DevTools 协议点一行弹出详情。
- 依赖已齐：`bind.rs` 经程序宏导出（0303、0305），`watch` 走阻塞线程池与异步任务（0306），客户端里的 `app://` 加载（0205）都在树里。
- 未验证：Android 与 iOS 目标没有装，等 1506 的目标矩阵。
- 待做：10 个目标的视觉基准（1506）与端到端出图（1504）。
