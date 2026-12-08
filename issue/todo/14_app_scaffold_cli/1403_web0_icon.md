# 1403 SVG 智能裁剪与 5 端图标/产品图（web0-icon）

目标包: web0-icon
目标文件: ./crate/web0_icon/Cargo.toml, ./crate/web0_icon/src/lib.rs, ./crate/web0_icon/src/svg.rs, ./crate/web0_icon/src/platform.rs, ./crate/web0_icon/src/product.rs
前置依赖: 1402

## 一、闭环目标

纯 Rust 实现零外部重依赖的矢量图标裁剪与全平台产品图流水线：从应用开发者提供的单个 SVG（及可选自定义产品原图）出发，按 `web0.nt` 的裁切框、安全区留白、底色与圆角配置，一次生成全部 5 端规范的应用图标、Adaptive Icon、启动图、托盘模板图与安装器展示图。

## 二、核心设计与规范要求

1. 纯 Rust SVG 渲染引擎（`resvg` + `tiny-skia` + `image`），不依赖 Inkscape、ImageMagick 或 macOS `iconutil`（保证可在 Linux 容器内交叉生成全 5 端图标含 `.icns`/`.ico`）：
   - **SVG 智能裁剪**：支持归一化裁剪区域 `crop: [x, y, w, h]`（只取 SVG 画布指定子框放大渲染，保持矢量无损清晰度）、自动紧致包围盒裁剪 `auto_trim`、安全区比例留白 `padding`（如 `0.1` 表示四边各留 10%）、纯色/渐变底板 `bg` 与超椭圆/圆角遮罩 `radius`。
2. 5 端应用图标精准产出（支持按内容哈希缓存跳过未改动重算）：
   - **macOS**：完整 `.icns`（包含 `icp4`..`ic10` 从 16x16 到 1024x1024 `@1x/@2x` 全部标准块，按 macOS HIG 安全区缩放）；
   - **Windows**：多分辨率 `.ico`（16、24、32、48、64、128、256 PNG/BMP 帧，支持 PE 资源写入）；
   - **Linux**：`hicolor` 主题多尺寸 PNG（16、32、48、64、128、256、512）及 SVG 副本；
   - **Android**：`mipmap-mdpi` 至 `xxxhdpi` 全套图标 + Android 8+ Adaptive Icon（`ic_launcher_foreground.png`、`ic_launcher_background.xml`/PNG、`ic_launcher_round.png` 与 `mipmap-anydpi-v26/ic_launcher.xml`）；
   - **iOS**：`AppIcon.appiconset/` 全部尺寸 PNG 与 `Contents.json`，**自动剥离 Alpha 通道**并与 `icon_bg`（默认白底）合成，符合 App Store 上架防拒审规范。
3. 自定义产品图生成（`product.rs`）：
   - **启动图（Splash）**：支持自定义 SVG 或高分辨率 PNG，按各移动端/桌面尺寸做 `contain`/`cover` 安全裁切；
   - **系统托盘图（Tray）**：从 `tray_icon` SVG 生成 macOS `@1x/@2x` 单色 Template 图、Windows 16/32 `.ico`、Linux 22/48 PNG；
   - **安装器产品图（Banner）**：生成 macOS `.dmg` Retina 背景图与 Windows 安装包侧图/顶图 BMP/PNG。
4. 性能与代码规范：大分辨率栅格化复用单个 `Pixmap` 缓冲，逐像素 Alpha 混合与去透明单次循环完成，避免重复分配。

## 三、测试

- `cargo test -p web0-icon`：使用内置测试 SVG，验证带 `crop` 与 `radius` 渲染输出有效 `.icns` 头/块结构、`.ico` 目录项数、Android `mipmap` 目录与 XML、iOS `AppIcon` 全部 PNG 为不透明 RGB（无 Alpha）、以及产物缓存命中跳过。

## 四、相对参考路径

- `./crate/web0_cfg/src/manifest.rs`
- `./skill/rust.md`

## 五、验收标准与执行命令

- `cargo test -p web0-icon` 全绿，`./sh/clippy.sh` 零警告。
