# 1403 SVG 智能裁剪与 5 端图标/产品图（web0_icon）

目标包: web0_icon
目标文件: ./crate/tool/icon/Cargo.toml, ./crate/tool/icon/src/lib.rs, ./crate/tool/icon/src/error.rs, ./crate/tool/icon/src/svg.rs, ./crate/tool/icon/src/cache.rs, ./crate/tool/icon/src/codec.rs, ./crate/tool/icon/src/platform.rs, ./crate/tool/icon/src/product.rs, ./crate/tool/icon/tests/icon.rs, ./crate/tool/icon/examples/gen.rs
前置依赖: 1402

## 一、闭环目标

纯 Rust 实现零外部重依赖的矢量图标裁剪与全平台产品图流水线：从应用开发者提供的单个 SVG（及可选自定义产品原图）出发，按 `web0.nt` 的裁切框、安全区留白、底色与圆角配置，一次生成全部 5 端规范的应用图标、Adaptive Icon、启动图、托盘模板图与安装器展示图。

## 二、核心设计与规范要求

1. 纯 Rust SVG 渲染引擎（`resvg` + `tiny-skia` + `image`），不依赖 Inkscape、ImageMagick 或 macOS `iconutil`（保证可在 Linux 容器内交叉生成全 5 端图标含 `.icns`/`.ico`）：
   - **SVG 智能裁剪**：支持归一化裁剪区域 `crop: [x, y, w, h]`（只取 SVG 画布指定子框放大渲染，保持矢量无损清晰度）、自动紧致包围盒裁剪 `auto_trim`、安全区比例留白 `padding`（如 `0.1` 表示四边各留 10%）、纯色底板 `bg` 与圆角遮罩 `radius`（超椭圆没有做，只有圆角）。
   - `Logo::auto_trim()` 取 `usvg` 根节点含描边的包围盒，交到画布上，按画布归一成 `crop`；清单加 `icon_trim: yes`（`./crate/tool/cfg/src/manifest.rs`），打开后 `icon_crop` 不生效。图形在画布上只占一小块时用它，四周的留白不跟着进图标。
2. 5 端应用图标精准产出（支持按内容哈希缓存跳过未改动重算）：
   - **macOS**：完整 `.icns`，`icp4` 到 `ic10` 七个块加 `ic11` 到 `ic14` 四个 Retina 块，共 11 个块；Retina 块复用同尺寸块的 PNG，不重复栅格化。
   - **Windows**：多分辨率 `.ico`（16、24、32、48、64、128、256），128 以下是 DIB 帧（32 位 BGRA 加 AND 掩码，任何版本的 Windows 都读），128 与 256 是 PNG 帧；容器字节自己写，可直接写进 PE 资源。
   - **Linux**：`hicolor` 主题多尺寸 PNG（16、32、48、64、128、256、512）及 SVG 副本。
   - **Android**：`mipmap-mdpi` 至 `xxxhdpi` 全套图标 + Android 8+ Adaptive Icon（`ic_launcher_foreground.png`、`ic_launcher_background.xml`、真圆形的 `ic_launcher_round.png` 与 `mipmap-anydpi-v26/ic_launcher.xml`）。
   - **iOS**：`AppIcon.appiconset/` 15 个尺寸的 PNG 与 `Contents.json`，18 个槽位（iPad 复用 iPhone 的同尺寸图），**自动剥离 Alpha 通道**（写成 RGB PNG，不是把 alpha 置 255）并与 `icon_bg`（默认白底）合成，符合 App Store 上架防拒审规范。
3. 自定义产品图生成（`product.rs`）：
   - **启动图（Splash）**：来源是 `Art`，`Art::Logo` 是 SVG，`Art::Png` 是 `Png::open` 读进来的 PNG；按 `Frame` 的宽高做 `contain`/`cover`。SVG 按适配需要的边长直接渲染，不重采样；PNG 用 Lanczos 重采样一次。`phone` 另给安卓竖屏 `mdpi` 到 `xxxhdpi` 五个密度。
   - **系统托盘图（Tray）**：`tray` 从 `tray_icon` SVG 生成 macOS 22 pt 模板图的 `@1x/@2x`、Windows 16/32 `.ico`（DIB 帧）、Linux 22/48 PNG；只要一张模板图用 `tray_template`。
   - **安装器产品图（Banner）**：`installer` 生成 macOS `.dmg` Retina 背景图（660×400 点的两倍，1320×800）与 Windows 安装包侧图（164×314）、顶图（55×58），各有 24 位 BMP 与 PNG 两份。
4. 性能与代码规范：去预乘、圆角覆盖与去 alpha 是一次遍历像素（`finish`），不额外分配；系统字体一次进程只读一次，且只有带 `text` 的 SVG 才读；`hex` 用查表。
5. 依赖只有 `resvg`（它再导出 `usvg` 与 `tiny-skia`，不单独依赖 `tiny-skia`，避免版本错配）、`image`（只开 png，用来编码与读回 PNG）、`sha2`（缓存键）、`sonic-rs`（缓存 JSON）、`thiserror`。BMP、DIB、`.ico`、`.icns` 的容器都在 `codec.rs` 里自己写。
6. 渲染路径：`Logo::parse` 读一次 SVG，`render(look, side, opaque)` 按需栅格化。坐标是「裁切框取子框 → 放进留白后的正方形 → `contain` 居中」，`radius` 用解析式圆角覆盖率改 alpha，`opaque` 再去 alpha。`tiny-skia` 的像素是预乘的，`finish` 在同一遍里转回直通 alpha，否则半透明边缘会偏暗。
7. 缓存是整套粒度（`cache.rs`）：一套产物在 `icon-cache.json` 里记一个键（logo 文本摘要、系统字体文件的位置与修改时间、`Look` 四个参数、平台标签），键相同且这套产物的**每个文件**都在才整套跳过；logo、参数或字体一变，键变，整套重画；删掉整套里任何一个文件也整套重画。缓存文件与产物同目录，组包时只拷各套清单里的文件，不要整目录拷。
8. iOS 的槽位合成到 `icon_bg`（留空时白底）后去 alpha；`Contents.json` 的 18 个槽位按 idiom、size、scale 显式写在表里，不由尺寸反推。
9. Android 的 Adaptive 前景是 108 dp 画布，留白取 `max(pad, 0.17)`，对应系统安全区约 72 dp 可见。
10. `Look` 的字段不公开，只能经 `Look::new` 构造：裁切框越界报 `Error::Crop`，`pad` 不在 0 到 0.5 之间报 `Error::Pad`（到 0.5 图标就没有可画的地方），`radius` 不是有限数报 `Error::Radius`，超出 0 到 1 夹回边界。`cfg` 的 `Manifest::check` 同样把 `icon_pad` 限在 0.5 以下、`icon_radius` 限在 0 到 1，各有自己的错误变体 `Pad` 与 `Radius`，不再借用 `Error::Crop`。
11. 目录参数都是 `impl AsRef<Path>`，`"dist/mac"` 这样的字面量可以直接传；README 的示例在 `lib.rs` 里是一个只编译不运行的文档测试，改了接口而忘了改文档会编译失败。
12. `.ico` 的 DIB 帧里像素行与 AND 掩码都自底向上写。二审时抓到一个 bug：像素行曾按自顶向下写、只有掩码是倒的，Windows 会把 16 到 64 的帧上下颠倒显示；不对称的 logo 能测出来。零尺寸的 `Frame` 返回 `Error::Frame`，不走进 `image` 的恐慌。

## 三、测试

- `cargo test -p web0_icon`：单元 4 个（颜色解析、`Look` 的四个错误与夹取、圆角与去 alpha 落到像素、`auto_trim` 的包围盒与描边），集成 13 个（`tests/icon.rs`，用内置测试 SVG）：DIB 帧的行序（上下不对称的 logo）、空的 `Frame` 报错、缓存文件损坏或被手改时整套重画；`.icns` 11 个块的字节结构、`.ico` 七帧里 128 以下是 DIB 且头部长度翻倍、AND 掩码标出透明角、128 与 256 是 PNG；Android `mipmap` 目录、圆形图标与 XML、底色资源；iOS 15 张 RGB PNG 且不含 alpha 通道、`Contents.json` 的 idiom 计数；缓存命中不碰文件、改参数重画、整套里删一个文件整套重画；半透明 logo 的颜色保持；`contain`/`cover` 的留白与居中；PNG 源的重采样与手机启动图五档、PNG 换了内容键就变；托盘三端、`.ico` 两帧、安装器 BMP 的头与像素、`.dmg` 背景的尺寸。另有 1 个只编译的文档测试。二审子代理用 python 的 struct 逐字节核对了真实产物的 ICO 目录项、DIB 头与掩码、BMP 的头与行补齐、ICNS 的大端长度。
- `cargo test -p web0_cfg`：`icon_trim` 的默认值与回读，`icon_pad` 与 `icon_radius` 出界时的错误文本。
- 2026-12-08 用系统工具验收一份真实产物（渐变底、白圆、`text` 文字）：`file` 认出 `AppIcon.icns` 为 "Mac OS X icon, icp4 type"、`AppIcon.ico` 为 "7 icons, 16x16, 32 bits/pixel…"、`tray.ico` 为 "2 icons"、两份 BMP 为 "PC bitmap, Windows 3.x format … x 24"；`iconutil -c iconset` 把 `.icns` 往返成 11 个尺寸的 iconset；`sips` 读出 `.dmg` 背景 1320×800、侧图 164×314 且 `hasAlpha: no`。审查子代理另用 `actool` 编译过 `AppIcon.appiconset`：exit 0、无警告、产物 `hasAlpha: no`。
- 文字一开始缺失，原因是 `usvg` 的 `Options` 默认没有字体库，`text` 元素被静默跳过；`Logo::parse` 给带 `text` 的 SVG 装上系统字体后正常。容器里没有字体时仍会跳过，文档已写明。

## 四、相对参考路径

- ./crate/tool/cfg/src/manifest.rs
- ./skill/rust.md

## 五、验收标准与执行命令

- `cargo test -p web0_icon` 全绿，`./sh/clippy.sh` 零警告。
