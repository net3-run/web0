# 0204 嵌入方必须实现的界面处理

目标包: embed
目标文件: ./embed/client/dialogs.h, ./embed/client/dialogs.cc, ./embed/client/permissions.h, ./embed/client/permissions.cc, ./embed/client/clipboard_mac.mm, ./embed/client/context_menu.cc, ./embed/BUILD.gn
前置依赖: 0203

## 一、闭环目标

`//content` 把所有需要界面的决定都交给嵌入方。客户端给出最小但完整的一套：权限请求、JS 对话框、剪贴板、拖放、文件选择、右键菜单、查找与缩放。`clipboard`、`drag-drop`、`file-dialog`、`macos-private-api` 四个 Core 特性在这里落地。

## 二、核心设计与规范要求

1. 权限：实现嵌入方的权限委托。默认策略可配置：全部拒绝、全部允许、按来源列表。不弹提示条。
2. JS 对话框（`alert`、`confirm`、`prompt`）：`WebContentsDelegate::GetJavaScriptDialogManager` 返回自己的实现，macOS 上用 `NSAlert`。配置里可以设成静默应答。
3. 文件选择：覆盖 `WebContentsDelegate::RunFileChooser`。`file-dialog` 开时打开系统选择器，关时 `<input type=file>` 没有动作。
4. 剪贴板：`clipboard` 开时接系统剪贴板，关时读写得到空值。
5. 拖放：`drag-drop` 开时启用拖入与拖出，关时忽略。
6. 右键菜单：`WebContentsViewDelegate::ShowContextMenu` 给出最小菜单（复制、粘贴、全选、重新加载；“检查元素”随 `devtools`）。
7. 查找、缩放、全屏：`WebContentsDelegate` 的对应入口接系统行为，不另做界面。
8. `macos-private-api` 是客户端自己的签名与授权选择，不透传任何上游包。加载第三方签名的插件库时，macOS 的 Hardened Runtime 还要求 `disable-library-validation` 授权，Chromium 树里没有现成做法，打包时处理（1203）。
9. 四个特性都是 Core：只改 `embed/`，不动上游。
10. 嵌入方没实现的委托，`//content` 的默认行为多半是静默忽略。逐个核对默认实现，不把“没反应”当成“已实现”。

## 三、测试

- 每个能力各一例，关掉对应特性后页面不崩、调用得到空值。
- 权限三种策略各一例，跨源 iframe 的请求按策略处理。

## 四、相对参考路径

- `./engine/src/content/public/browser/web_contents_delegate.h:492`
- `./engine/src/content/public/browser/web_contents_delegate.h:516`
- `./engine/src/content/public/browser/web_contents_delegate.h:572`
- `./engine/src/content/public/browser/web_contents_view_delegate.h:80`
- `./engine/src/content/public/browser/javascript_dialog_manager.h:21`
- `./engine/src/content/public/browser/permission_controller_delegate.h:39`
- `./engine/src/content/public/browser/file_select_listener.h:15`

## 五、验收标准与执行命令

- 客户端里权限、对话框、剪贴板、拖放、文件选择、右键菜单逐项手工验收通过；特性关闭的构建对应项失效且不崩。
