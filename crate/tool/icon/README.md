[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_icon

一个 SVG 生成五端的应用图标与产品图，纯 Rust，不调用 Inkscape、ImageMagick 或 `iconutil`，在 Linux 容器里也能生成 `.icns` 与 `.ico`。

应用的图标来自 `web0.nt` 里的 `logo` 与几个裁剪参数：裁切框、留白、底色、圆角。这个 crate 把这些参数落成像素，再按各平台的规范打包。

- [使用](#使用)
- [裁剪](#裁剪)
- [五端产物](#五端产物)
- [产品图](#产品图)
- [缓存](#缓存)
- [接口](#接口)

## 使用

```rust
use web0_icon::{Logo, Look, platform};

let svg = std::fs::read_to_string("asset/logo.svg")?;
let logo = Logo::parse(&svg)?;
let look = Look::new([0.1, 0.1, 0.8, 0.8], 0.06, "1a73e8", 0.22)?;

platform::mac("dist/mac", &logo, look)?;                    // AppIcon.icns
platform::win("dist/win", &logo, look)?;                    // AppIcon.ico
platform::linux("dist/linux", &logo, look, &svg)?;          // hicolor 主题
platform::android("dist/android", &logo, look)?;            // mipmap 与 Adaptive Icon
platform::ios("dist/ios/AppIcon.appiconset", &logo, look)?; // 全部槽位与 Contents.json
```

## 裁剪

`Look` 的四个参数与清单一一对应：

- `crop`：`icon_crop`，`[x, y, 宽, 高]`，都是相对整幅的比例。只渲染这一框，放大到目标尺寸，矢量无损。
- `pad`：`icon_pad`，四边留白，相对图标边长的比例，要小于 0.5，再大图标就没有可画的地方。
- `bg`：`icon_bg`，`RRGGBB`，空串表示透明。
- `radius`：`icon_radius`，圆角，相对半边长的比例，`1` 是整圆；出了 0 到 1 就夹回边界。

渲染时先铺底色，再按 `contain` 把裁切框放进留白后的正方形，最后裁圆角。去预乘、裁圆角与去 alpha 合并为一次遍历像素，不额外分配。

图形在画布上只占一小块时，四周的大片留白会跟着进图标。`Logo::auto_trim()` 给出 SVG 实际画了东西的那一块（含描边），当作 `crop` 传给 `Look::new` 就只取这一块；清单里写 `icon_trim: yes` 是同一个效果。

`text` 元素要有字体才能画：带 `text` 的 SVG 才去读宿主机的系统字体，一次进程只读一次。交叉编译的容器里常常没有字体，此时文字会被静默跳过，所以要稳定复现的图标把文字转成路径，或者换一份只含图形的 SVG。

## 五端产物

- macOS：`AppIcon.icns`，`icp4` 到 `ic10` 七个块，加 `ic11` 到 `ic14` 四个 Retina 块，每块是一张 PNG。
- Windows：`AppIcon.ico`，16 到 256 七帧。128 以下是 DIB，任何版本的 Windows 都读；128 与 256 是 PNG。
- Linux：`hicolor/<边长>x<边长>/apps/web0.png` 七个尺寸，加 `hicolor/scalable/apps/web0.svg`。
- Android：`mipmap-<密度>/ic_launcher.png`、圆形的 `ic_launcher_round.png`、`ic_launcher_foreground.png`（108 dp 的 Adaptive 前景，四边至少留 18 dp），`mipmap-anydpi-v26/ic_launcher.xml` 与 `values/ic_launcher_background.xml`。
- iOS：`AppIcon.appiconset/` 里 15 个尺寸的 PNG 与 `Contents.json`；15 张图覆盖 18 个槽位，iPad 复用 iPhone 的同尺寸图。

iOS 的槽位不透明：先合成到 `icon_bg`（留空时白底），再写成不带 alpha 通道的 RGB PNG，符合上架要求。

## 产品图

产品图的来源是 `Art`：`Art::Logo` 把 SVG 走一遍 `Look`，`Art::Png` 是 `Png::open` 读进来的 PNG，原样使用，`Look` 不碰它。

```rust
use web0_icon::product::{Art, Fit, Frame, Png, installer, phone, splash, tray};

let art = Art::Logo(&logo);
splash("dist", "splash.png", art, look, Frame::cover(2048, 1536))?; // 窗口两倍的桌面启动图
phone("dist/splash", art, look, Fit::Cover, None)?;                  // 安卓竖屏，mdpi 到 xxxhdpi
tray("dist/tray", &logo, look)?;                                     // 托盘三端
let png = Png::open("asset/dmg.png")?;
installer("dist/installer", Art::Png(&png), art, look)?;             // dmg 背景与安装器图
```

- 启动图：`Frame` 给宽高与 `Contain`/`Cover`，`bg` 铺在图没盖到的地方。SVG 按适配需要的边长直接渲染，不重采样；PNG 用 Lanczos 重采样一次。
- 托盘：`tray` 写 macOS 的模板图 `tray-template.png`（22 pt）与 `tray-template@2x.png`、Windows 的 `tray.ico`（16 与 32，DIB 帧）、Linux 的 `tray-22.png` 与 `tray-48.png`。托盘图只取图形，丢掉底色与圆角；macOS 给模板图上色，另两端用 SVG 自己的颜色。只要一张模板图用 `tray_template`。
- 安装器：`installer` 写 macOS `.dmg` 的 Retina 背景 `dmg-background.png`（660×400 点的两倍），与 Windows 安装包的侧图 `win-side`（164×314）、顶图 `win-top`（55×58），各有一份 24 位 BMP（透明处铺白）与一份 PNG。

## 缓存

产物目录里有一份 `icon-cache.json`，每套产物在里面记一个键：logo 文本的摘要、系统字体文件的位置与修改时间、这组参数与产物标签（SHA-256）。键不变，并且这套产物的每个文件都还在，整套直接跳过，不再栅格化。

改了 logo、参数或字体，键就变，整套重画；删掉整套里的任何一个文件，也整套重画。

## 接口

- `Logo::parse(&str)`：读一份 SVG，`digest()` 给出它的摘要，`auto_trim()` 给出图形的包围盒。
- `Look::new(crop, pad, bg, radius)`：校验裁切框，越界返回错误；`pad` 不在 0 到 0.5 之间返回错误，`radius` 夹到 0 到 1。字段不公开，用 `crop()`、`pad()`、`bg()`、`radius()` 读；`is_opaque()` 说明底色与圆角是否让四角不透明。
- `platform::mac/win/linux/android/ios`：写一套图标，返回主文件或产物目录。
- `product::splash`、`phone`、`tray`、`installer`：见上文；尺寸常量 `DMG` 与 `WIN_BANNER_LI` 是安装器图的像素。

