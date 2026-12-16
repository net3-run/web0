[![license](https://img.shields.io/badge/license-MulanPSL--2.0-blue.svg)](https://license.coscl.org.cn/MulanPSL2)

# web0_cfg

应用清单与构建目标的模型，脚手架 CLI 与打包流程共用这一份。

一个 web0 应用由 `web0.nt` 描述：名字、包 ID、版本、前端页面、引擎特性、图标裁剪，以及五端的打包参数。这个 crate 读它，校验目标平台能不能用这组特性，算出引擎构建键。应用的运行期配置不在这里：入口是一个启动脚本，应用名、插件、权限与窗口形态都由它自己设置。

没有命令行，也没有文件读写：输入是文本，输出是值，怎么用由调用方决定。

- [读取清单](#读取清单)
- [目标](#目标)
- [构建键](#构建键)
- [校验](#校验)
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
plugin_li:
  - window
```

```rust
use web0_cfg::manifest::Manifest;

let app = Manifest::parse(text)?;
assert_eq!(app.start, "main.js");
assert_eq!(app.plugin_li, ["window"]);
```

没写的字段取默认值：`ui_dir` 是 `ui`，`start` 是 `main.js`，`link_mode` 是 `dylib`，`engine_preset` 是 `preset-standard`，图标不裁。字段表见下面的「清单字段」。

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

散列取闭合后的成员名：预设展开成它的成员、特性带上它蕴含的，去重排序后用逗号连接。预设名本身与 `macos-private-api` 不进散列。

```rust
use web0_cfg::{manifest::Manifest, target::Target};

let app = Manifest::parse(text)?;
let key = app.build_key(Target::MacArm64)?;
assert!(key.starts_with("160.0.8195.35-aarch64-apple-darwin-"));
```

iOS 不能开 JIT。清单里写了 `jit`，或者写了蕴含 JIT 的 `jit-baseline`，`check` 与 `build_key` 都返回错误。

## 校验

```rust
use web0_cfg::target::Target;

app.check(Target::IosArm64)?;        // 特性、裁剪框都在规则内
```

`check` 做三件事：表里有没有这几个特性名，这组特性在目标平台上能不能编（iOS 的 JIT），图标裁剪框是不是落在单位方框里且有面积，留白与圆角是不是比例值。应用怎么启动、窗口多大、加载哪些插件都不在这里：这些由启动脚本决定，清单只管打包时放什么。

## 清单字段

基本信息：

- `name`：应用名，进安装包与系统里显示的名字；运行期的 User-Agent 与窗口标题由启动脚本的 `web0.app.name` 决定。
- `id`：反向域名，Apple 上是 bundle id，Android 上是 application id。
- `version`：版本号。
- `ui_dir`：前端页面目录，默认 `ui`。
- `start`：入口，相对 `ui_dir`，是启动脚本（`.js` 或 `.mjs`），默认 `main.js`。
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

插件：

- `plugin_li`：打包时要带上的插件库，写名字或路径；运行期由启动脚本用 `web0.app.plugins` 决定加载哪些。

五端打包参数各一节：`macos`（分类、最低系统版本、授权文件、签名标识）、`win`（公司、描述、版权）、`linux`（桌面分类、关键词）、`android`（最低与目标 SDK、keystore、key alias）、`ios`（team、描述文件）。

