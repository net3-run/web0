[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_cfg

应用清单与构建目标的模型，脚手架 CLI 与打包流程共用这一份。

一个 web0 应用由 `web0.nt` 描述：名字、包 ID、版本、前端页面、引擎特性、图标裁剪，以及五端的打包参数。这个 crate 读它，校验目标平台能不能用这组特性，算出引擎构建键，再生成客户端运行期读的 `client.json`。

没有命令行，也没有文件读写：输入是文本，输出是值，怎么用由调用方决定。

- [读取清单](#读取清单)
- [目标](#目标)
- [构建键](#构建键)
- [校验与运行期配置](#校验与运行期配置)
- [清单字段](#清单字段)

## 读取清单

清单是 [NestedText](https://nestedtext.org)，一个键一行，列表与嵌套用缩进：

```
name: demo
id: org.example.demo
version: 1.0.0
ui_dir: ui
link_mode: static
engine_preset: preset-minimal
feature_li:
  - webgl
window:
  width: 1280
  frameless: yes
plugin_li:
  - window
```

```rust
use web0_cfg::manifest::Manifest;

let app = Manifest::parse(text)?;
assert_eq!(app.start, "index.html");
assert_eq!(app.window.width, 1280);
```

没写的字段取默认值：`ui_dir` 是 `ui`，`start` 是 `index.html`，`link_mode` 是 `dylib`，`engine_preset` 是 `preset-standard`，图标不裁。字段表见下面的「清单字段」。

## 目标

十个构建目标：五个系统各两个架构。别名是 `mac-arm64` 这种写法，也接受 Rust 三元组。

```rust
use web0_cfg::target::{Target, resolve};

let target = Target::by_name("aarch64-apple-darwin").unwrap();
assert_eq!(target, Target::MacArm64);
assert_eq!(target.os().to_string(), "mac");

// 一组目标：all、host，或者 desktop、mobile、mac、win …
let set = resolve("desktop")?;
assert_eq!(set.len(), 6);
```

## 构建键

引擎按特性组合编出不同的产物，用构建键区分。同一组特性与同一个目标，在哪台机器上都算出同一个键：

```
<内核版本>-<目标三元组>-<sha256 前 12 位>
```

散列只取清单里写出来的特性名，去重排序后用逗号连接；预设不展开也不参与散列，`macos-private-api` 同样不参与。

```rust
use web0_cfg::{build_key::build_key, target::Target};

let key = build_key("161.0.8207.0", Target::MacArm64, ["preset-minimal", "webgl"])?;
assert!(key.starts_with("161.0.8207.0-aarch64-apple-darwin-"));
```

iOS 不能开 JIT。清单里写了 `jit`，或者写了蕴含 JIT 的 `jit-baseline`，`check` 与 `build_key` 都返回错误。

## 校验与运行期配置

```rust
use web0_cfg::target::Target;

app.check(Target::IosArm64)?;        // 特性、裁剪框都在规则内
let json = app.client_json()?;       // 客户端读的那份
```

`check` 做三件事：表里有没有这几个特性名，这组特性在目标平台上能不能编（iOS 的 JIT），图标裁剪框是不是落在单位方框里且有面积，留白与圆角是不是比例值。`client_json` 只留运行期要用的字段：名字、页面目录、起始页、插件、协议名、允许的来源、`window` 一整节（尺寸、全屏、无边框）。引擎版本、构建参数、各端打包参数都不进。

## 清单字段

基本信息：

- `name`：应用名，进 User-Agent 和窗口标题。
- `id`：反向域名，Apple 上是 bundle id，Android 上是 application id。
- `version`：版本号。
- `ui_dir`：前端页面目录，默认 `ui`。
- `start`：起始页，相对 `ui_dir` 或一个网址，默认 `index.html`。
- `link_mode`：`dylib`、`static` 或 `rebuild`，默认 `dylib`。

引擎与裁剪：

- `engine_preset`：预设，默认 `preset-standard`；写了空值算错，不当作默认。
- `feature_li`：在预设之外打开的特性。
- `engine_ver`：内核版本，留空取默认引擎包的版本。
- `mirror_url`：引擎包镜像，留空取官方发布源。

图标与产品图：

- `logo`：源 SVG，默认 `logo.svg`。
- `icon_crop`：裁切框 `[x, y, 宽, 高]`，都是相对整幅的比例，默认整幅。
- `icon_pad`：图标四周留白，相对边长的比例，要小于 0.5，否则图标没有可画的地方。
- `icon_bg`：底色，`RRGGBB`，留空透明。
- `icon_radius`：圆角，相对半边长的比例，0 到 1，`1` 是整圆。
- `icon_trim`：只取 SVG 实际画了东西的那一块（含描边）当裁切框，默认否；打开后 `icon_crop` 不生效。图形在画布上只占一小块时用它，四周的大片留白不会跟着进图标。
- `splash`、`tray_icon`、`dmg_bg`、`win_banner`：启动图、托盘图与两张安装器展示图。

窗口：

- `window`：`width` 与 `height` 默认 1024 乘 768，`fullscreen` 默认否，`frameless` 默认否（没有标题栏与边框，页面自己画）。

插件与安全：

- `plugin_li`：插件名或库路径。
- `plugin_scheme`：页面导入插件用的协议，默认 `web0`。
- `origin_li`：允许导入插件的来源。

五端打包参数各一节：`macos`（分类、最低系统版本、授权文件、签名标识）、`win`（公司、描述、版权）、`linux`（桌面分类、关键词）、`android`（最低与目标 SDK、keystore、key alias）、`ios`（team、描述文件）。

