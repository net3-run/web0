[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# 托盘插件

web0 的系统托盘插件：状态栏图标、菜单与点击回调，以独立的外部插件交付，页面按需导入。

客户端内核零托盘代码。应用在启动脚本里用 `loadPlugin(['tray'])` 启用它，页面即可 `import` `web0:tray`。所有桌面操作经宿主的 UI 线程完成，回调经通道回到页面的线程。

```js
import { create, iconSet, menuSet, onClick, rm } from 'web0:tray'

// 建图标，键值对可选，OPT_TITLE 是按钮上的文字
const tray = await create([[OPT_TITLE, 'web0']])

// 图标：RGBA 像素，一像素 4 字节
await iconSet(tray.id(), rgba, 16, 16)

// 菜单：分隔线只画线，其余字段省略即默认
await menuSet(tray.id(), [
  { id: 'about', title: '关于' },
  { separator: true },
  { id: 'quit', title: '退出', checked: false, enabled: true },
])

// 点击：按钮给空串，菜单项给自己的 id
onClick(tray.id(), id => console.log(id))

// 移除；不调则在句柄回收、页面关闭时移除
await rm(tray)
```

- [接口](#接口)
- [生命周期](#生命周期)
- [平台](#平台)

## 接口

- `create(opt_li) -> Promise<Tray>`：建图标。`opt_li` 是 `[[键, 值], ...]`，键为常量 `OPT_TITLE`（按钮文字），顺序无关、可省略，未知键忽略。平台没有托盘时拒绝，错误为 `tray unsupported on this platform`。
- `tray.id()`：托盘的数字 id，`iconSet`、`menuSet`、`onClick` 以它点名托盘。
- `rm(tray) -> Promise<void>`：移除并销毁图标，调用返回时图标已不在状态栏。
- `iconSet(id, rgba, width, height) -> Promise<void>`：设图标。`rgba` 是 `Uint8Array`，长度必须等于 `width * height * 4`，页面字节零拷贝读入，钉住穿越 UI 线程的往返。
- `menuSet(id, item_li) -> Promise<void>`：设菜单。每项 `{ id, title, checked, enabled, separator }`，缺省即默认（无勾选、可用）；`separator: true` 的项只画分隔线，其余字段弃用。
- `onClick(id, cb)`：挂点击回调，参数是菜单项 id，图标本身给空串。再调即替换，传 `null` 清除。

`create`、`rm`、`iconSet`、`menuSet` 返回 Promise，应答在 UI 线程的任务落地之后。

## 生命周期

托盘图标在三种时刻消失：

- 页面调 `rm`，返回时图标已从状态栏移除。
- 页面丢掉句柄且未调 `rm`：句柄释放时把托盘 id 投递到主队列，图标随即从状态栏移除。
- 上下文销毁，资源按宿主的顺序释放，句柄释放时同样投递移除。

同一托盘的 `rm` 与句柄释放只移除一次。回调函数只经托盘自身的通道被宿主持有，插件不把任何 JS 值留在自己的状态里，页面堆中不因此产生环。

图标存在期间托盘持有一次宿主保活：窗口全部关闭后进程不退出，`rm` 或句柄释放后恢复正常的退出判定；上下文先关闭时宿主把剩余计数清零，不依赖句柄释放。应用因此不必再调 `keepAlive(true)`。

## 平台

- macOS 完整实现：`NSStatusBar` + `NSStatusItem`，长度自适应内容。
- Windows、Linux、Android、iOS 第一版不做原生实现：`create` 返回错误 `tray unsupported on this platform`，其余函数照常，但对不存在的托盘报 `the tray is gone`。

