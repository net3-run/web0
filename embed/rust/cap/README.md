[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_cap

web0 的能力词表：一份封闭的名字，说明一个调用者对一个窗口能做什么。

每一项能力是一个名字，也是一组位里的一位。窗口建出来时带着这份授权，宿主在碰原生窗口之前先问它。

名字写错就是拒绝，不会被当成更小的授权。

它随客户端在引擎的构建图里编成库，C++ 那边只留一层薄壳。同一份源码也是 cargo 工作区里的包，测试在这里跑。

- [能力](#能力)
- [使用](#使用)
- [接口](#接口)

- [能力](#能力)
- [使用](#使用)
- [接口](#接口)

## 能力

- `win:read`：读自己的边界、状态、标题、缩放比与平台能力表。
- `win:write`：改自己的边界、标题与显隐，移动、拖拽、最小化、最大化、还原、聚焦与关闭。
- `win:shape`：改自己的形态，即无边框、透明、置顶、鼠标穿透与转发、不进任务栏。
- `win:create`：开新窗口。
- `win:others`：按句柄操作别的窗口，范围按对方的授权。
- `msg:host`：与主脚本互发消息。
- `app:lifecycle`：保活与结束进程。

应用页面默认拿到 `win:read` 与 `win:write`，所以移动、最小化、改标题不用配置。其余能力要显式授予。网页窗口的授权是空的。

一次调用同时要两种能力时，缺一个就整次拒绝，不部分执行。

## 使用

```rust
use web0_cap::{Cap, CapSet};

// 启动脚本给一个窗口的授权：名单里的每一项都要在词表里。
let grant = CapSet::parse(&["win:read", "win:write", "win:shape"]).expect("已知的能力名");
assert!(grant.has(Cap::WinShape));
assert!(grant.subset_of(CapSet::ALL));

// 页面默认只有前两项。
assert_eq!(CapSet::app_page(), CapSet::parse(&["win:read", "win:write"]).unwrap());

// 调用者拿自己的授权给新窗口授权，不能超出自己的范围。
let ask = CapSet::parse(&["win:create"]).unwrap();
assert!(!ask.subset_of(CapSet::app_page()));
assert_eq!(CapSet::app_page().missing(ask), ask);
```

## 接口

- `Cap`：一项能力，有名字与位；`Cap::of_name` 查名字。
- `CapSet`：一个授权集合。`parse` 解析名单，`has` 查一项，`subset_of` 查是否越权，`missing` 给出缺少的几项，`name_li` 按位序给出名字。
- `CapSet::app_page`：应用页面的默认授权。
- `CapSet::ALL`：全部能力，主脚本持有。
- C 接口：`web0/include/web0_cap.h`，给客户端的 C++ 用，`web0_cap_of_name` 查位，`web0_cap_name` 反查名字，`web0_cap_subset` 查子集。跨 ABI 的文本跨度是 `Text`，与 `web0_policy`、`web0_site` 各有一份同名的定义：`//web0` 下的 crate 不能互相引用，cargo 工作区也不接受没有 `Cargo.toml` 的共享目录，这是既定的重复。

