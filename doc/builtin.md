# 内置模块的导出

由 `embed/plugin/builtin.cc` 的导出表生成，勿手改；改表后运行
`bun script/builtinDoc.js`。`bun script/builtinDoc.js --check` 校验本文件
与 README 的导出名单。

## web0:window

平台：桌面。

| 导出 | 能力 | 调用方 |
|---|---|---|
| `open` | `win:create` | main, page, worker |
| `close` | `win:write` | main, page, worker |
| `show` | `win:write` | main, page, worker |
| `hide` | `win:write` | main, page, worker |
| `move` | `win:write` | main, page, worker |
| `drag` | `win:write` | main, page, worker |
| `bounds` | `win:read` | main, page, worker |
| `boundsSet` | `win:write` | main, page, worker |
| `shapeSet` | `win:shape` | main, page, worker |
| `on` | `win:read` | main, page, worker |
| `off` | `win:read` | main, page, worker |
| `self` | `win:read` | page |
| `title` | `win:read` | main, page, worker |
| `minimize` | `win:write` | main, page, worker |
| `maximize` | `win:write` | main, page, worker |
| `restore` | `win:write` | main, page, worker |
| `focus` | `win:write` | main, page, worker |
| `set` | `win:write` | main, page, worker |
| `cap` | — | main, page, worker |
| `MODE_NORMAL` | — | main, page, worker |
| `MODE_FRAMELESS` | — | main, page, worker |
| `MODE_TRANSPARENT` | — | main, page, worker |
| `MODE_TOOL` | — | main, page, worker |
| `MODE_PET` | — | main, page, worker |
| `MODE_FULLSCREEN` | — | main, page, worker |
| `TRUST_APP` | — | main, page, worker |
| `TRUST_WEB` | — | main, page, worker |
| `NAV_EXTERNAL` | — | main, page, worker |
| `NAV_DENY` | — | main, page, worker |
| `NAV_ALLOW` | — | main, page, worker |
| `onMsg` | `msg:host` | page, worker |
| `postHost` | `msg:host` | page, worker |
| `send` | `msg:host` | main |
| `onHostMsg` | `msg:host` | main |

## web0:app

平台：桌面、移动端。

| 导出 | 能力 | 调用方 |
|---|---|---|
| `arg_li` | — | main, page, worker |
| `app_dir` | — | main, page, worker |
| `exe_dir` | — | main, page, worker |
| `name` | — | main, page, worker |
| `version` | — | main, page, worker |
| `keepAlive` | — | main |
| `exit` | — | main |
| `on` | — | main |
| `off` | — | main |
| `loadPlugin` | — | main |
| `allow` | — | main |
| `dir` | — | main |
| `DATA` | — | main |
| `CACHE` | — | main |
| `CONFIG` | — | main |
| `TEMP` | — | main |
