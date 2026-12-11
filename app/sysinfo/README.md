[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_app_sysinfo

web0 的参考应用：一块系统信息面板。

CPU 每核占用、内存与交换、磁盘与读写速率、每块网卡的上行下行、温度、进程表，每秒刷新。点表头排序，输入关键字按名称或 PID 过滤，点一行看进程详情。

读数由 Rust 插件用 [sysinfo](https://docs.rs/sysinfo) 取自主机，各平台同一份代码。页面是纯 JS 的 ESM，不打包，不用框架。插件 SDK 的同步直调、带参调用、异步推送与零拷贝缓冲都在这一个应用里用到，新功能先在它上面验收。

- [现状](#现状)
- [目录](#目录)
- [页面看到的插件](#页面看到的插件)
- [采样器](#采样器)
- [在浏览器里开发](#在浏览器里开发)
- [测试](#测试)

## 现状

采样器、页面与清单已就位。把采样结果接到 `web0:sysinfo` 的绑定要等插件 SDK 落地，在那之前，客户端里打开的也是假数据源。

六个桌面目标（macOS、Windows、Linux 各有 arm64 与 x86-64）已通过 `cargo check`；Android 与 iOS 等交叉编译的流程就绪后再验证。

## 目录

- `web0.nt`：清单，只写名字、标识、版本、图标、页面目录与插件。
- `src/sampler.rs`：读主机，把 `sysinfo` 的读数变成页面要的结构。
- `src/error.rs`：错误，`sysinfo` 的错误透明转发。
- `ui/`：页面。`index.html` 是一副空骨架，`panel.js` 建一次再原地更新，`format.js` 管数字的写法，`mock.js` 是假数据源。
- `test/main.nt`：视觉脚本，离屏启动后等表格出现再截图。

## 页面看到的插件

页面只认 `web0:sysinfo`。约定写在 `ui/mock.js` 的开头，`src/bind.rs` 按它实现。

| 调用 | 给出 | 用到的能力 |
|---|---|---|
| `info()` | 系统名、内核版本、主机名、架构、开机时间、CPU 型号与核数 | 同步 |
| `all()` | 一轮读数：每核占用、总占用、负载、内存、交换、磁盘、网卡、温度、风扇、进程数 | 同步，其中 `cpu_li` 是零拷贝缓冲 |
| `process_li(sort, filter)` | 进程表，`sort` 取 `memory`、`cpu`、`name`、`pid`，`filter` 匹配名称或 PID | 带参 |
| `process_detail(pid)` | 表格放不下的那一行：命令行、程序与目录、父进程、启动时间、累计处理器时间、虚拟内存与读写速率 | 带参 |
| `unavailable_li()` | 这个平台不提供的列表名 | 同步 |
| `watch(kind, ms, cb)`、`unwatch(id)` | 每隔 `ms` 毫秒推一次取数函数 `kind` 的结果，在页面的线程之外；`ms` 取 200 毫秒到一天 | 异步 |
| `cpu()`、`memory()`、`net_li()`、`temperature_li()`、`fan_li()` | `all()` 的一块 | 同步 |

平台上取不到的列表照样有，回来是空的，名字在 `unavailable_li()` 里，页面在那个位置写「此平台不提供」。`sysinfo` 不读风扇，所以风扇在哪个平台都是这一句。

`watch` 读主机在页面的线程之外，取数函数只读最近一轮，不等这次读数。周期不能短于 CPU 的读数间隔，短了抛 `RangeError`。watch 无法继续时（比如采样器建不起来）推一次 `{ error }` 就停，此后这个 id 用 `unwatch` 返回 false。`unwatch` 之后不再推新的一轮，停止那一刻已经在途的一次推送仍可能到达。

## 采样器

`Sampler` 持有 `sysinfo` 的系统、磁盘、网卡与传感器，每次 `sample()` 刷新一遍。速率是两次读数之差除以间隔，CPU 占用也靠上一次读数，所以两次读数至少隔 `MINIMUM_CPU_UPDATE_INTERVAL`，来早了的调用会等够这个间隔。第一次读数没有前一次可比，不等，速率全为零。

速率、内存、进程表的排序与过滤是不依赖主机的纯函数，测试喂的是数字，不看跑测试的那台机器：

- `rate(count, elapsed)`：间隔为零时给零，不出除零。
- `memory(total, available)`：已用是总量减可用，三者恒自洽。
- `proc_li(proc_li, sort, text)`：按列排序，按名称或 PID 过滤，不分大小写；PID 过滤把每个命中行的 PID 转成字符串再比对。

`sysinfo` 的特性按目标裁：桌面开 `system`、`disk`、`network`、`component`，Android 与 iOS 不开 `component`，由 `Cargo.toml` 的目标依赖表写定。

## 在浏览器里开发

页面在没有 `web0:` 的普通浏览器里自动改用 `ui/mock.js`，读数是自己会走的假数据，页脚会标明。改界面不必启动客户端：

```sh
cd app/sysinfo/ui && python3 -m http.server 8000
```

地址带 `?absent=temperature_li,process_li` 可以看平台不提供这些列表时的样子。

页面用了 ES 模块，`file://` 打不开，要走本地 HTTP；客户端里由 `app://` 加载。

## 测试

```sh
cargo test -p web0_app_sysinfo
```

