# 界面测试

页面在 `ui/`，视觉测试的脚本在 `test/main.nt`，输出在 `out/`。

## 跑

```sh
web0-cdp run test/main.nt --chrome --out out
```

`--chrome` 用系统 Chrome 打开 `ui/` 下的页面，不需要构建客户端。开发页面时先走这一条。

装了 `web0` CLI 之后，同一条路可以走 `web0 dev --chrome`。

客户端就绪后换成 `--app`：

```sh
web0-cdp run test/main.nt --app <bundle 或目录> --out out
```

## 看

先看 `out/report.md`：每步一行，`pass` 或 `fail` 加原因，以及耗时与差异比例。有失败时报告停在第一个失败步。

退出码：`0` 全过，`2` 参数或脚本写错，`3` 浏览器没起来，`4` 有失败步。

图在 `out/`：

- `shot` 写下的 PNG 就是页面当时的样子。
- 与 `golden` 比较时，不同的像素标红，写在同名 `.diff.png` 里，一眼看出坏在哪。
- 第一次没有基准图：把 `out/` 里的图拷到 `test/golden/`，再在脚本里给 `shot` 加 `golden`。

## 写

脚本是 NestedText，一项一步：

```text
open: index.html
size: 1280x800
dpr: 2
step_li:
  - wait: .row
  - wait_ms: 300
  - shot: page.png
  - eval: document.querySelectorAll('.row').length
    expect: 3
  - click: "#button"
  - type: "#filter"
    text: docker
```

- `open` 是 `ui/` 下的页面，`size` 与 `dpr` 决定图的尺寸。
- `eval` 的 `expect` 按类型比较：`true` 是布尔，`3` 是数字，其余是字符串。
- 值两头的引号会去掉，所以选择器里带空格也照写：`type: "#proc input"`。
- `shot` 的文件名是 `out/` 下的相对路径。
- `golden` 是脚本目录下的相对路径，阈值 `threshold` 按平台可覆盖：`threshold_macos`、`threshold_linux`、`threshold_win`。

改页面之后重跑，先看图，再看报告。
