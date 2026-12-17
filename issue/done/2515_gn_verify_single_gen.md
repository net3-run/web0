# 2515 gnVerify 单次 GN 生成

目标包: script
目标文件: ./script/lib/gnRun.js, ./script/build.test.js, ./script/gnGen.test.js
前置依赖: 无

## 一、闭环目标

每次非 dry-run 的 `bun script/build.js` 或 `gnGen.js` 都执行两次完整生成：`gn gen` 写输出目录之后，再跑 `gn args --list`，只为拿到 GN 声明的参数名。这棵树有 5031 个构建文件、37,511 个目标，一次 `gn gen` 数十秒，第二次把 GN 阶段的墙钟翻倍。GN 在 `gn gen` 时本就会对 `args.gn` 里不声明的参数发出警告，第二次生成是多余的。

## 二、核心设计与规范要求

1. 删掉 `gn args --list` 进程。`gnVerify` 改为读 `gn gen` 的输出（实测警告在 stdout，`cmdRun` 把两路合并后交给解析）：出现「Build argument has no effect」警告时，按警告里的行号回查本次刚写出的 `args.gn` 取参数名，报参数错误；出现 ERROR 走既有的错误文本提取。
2. 开工第一步在真树上实测一次 `gn gen` 对无效参数的输出格式，把实测输出贴进实现记录。`engine/src/.gn` 的注释只是间接佐证。
3. `build.test.js` 的 gn 替身跟着改：一次非 dry run 只 spawn 一次 `gn`。

## 三、测试

- `bun test --path-ignore-patterns='engine/**' script/build.test.js script/gnGen.test.js` 全过，替身断言一次非 dry run 只 spawn 一次 `gn`。
- `bun test --path-ignore-patterns='engine/**'` 全过。
- 真树上 `time bun script/gnGen.js`（非 dry）的 GN 段耗时相对改前约减半，数字写进实现记录。

## 四、相对参考路径

- ./script/lib/gnRun.js:50
- ./script/lib/gnRun.js:70
- ./script/lib/gnRun.js:174
- ./script/lib/baseGn.js:57
- ./engine/src/.gn:43

## 五、验收标准与执行命令

- 上述测试全过。
- `bun script/build.js --dry-run` 的行为不变。
- `bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`、`bun tool/featureMatrixCheck.js` 0 错误。
- 对改动文件 `bun fmt --check` 通过。
- 一次真实的 `bun script/build.js`（只建默认目标）退出码 0，ninja 无事可做。

### 实现记录（2026-12-17）

#### 实测：`gn gen` 对无效参数的输出

在 `engine/src` 下用 `buildtools/mac/gn gen` 对临时输出目录实测（真实 args.gn 追加未声明参数，实验后目录已删），警告在 stdout（stderr 为空），退出码仍为 0，`gn` 继续生成、按未指定处理该参数：

```
WARNING at build arg file (use "gn args <out_dir>" to edit):146:21: Build argument has no effect.
also_not_declared = false
                    ^----
The variable "also_not_declared" was set as a build argument
but never appeared in a declare_args() block in any buildfile.

To view all possible args, run "gn args --list <out_dir>"

The build continued as if that argument was unspecified.

Done. Made 37203 targets from 5015 files in 3554ms
```

- 行号指向本次刚写出的 `args.gn` 的行，列号指向值起始，解析只依赖行号。
- 一次 `gn gen` 只报一个未声明参数：4 个未声明参数（`aaa_first_unused`、`also_not_declared`、`bogus_param_xyz`、`third_unused_arg`）只出 1 条 WARNING，报的是字典序第一个；修掉一个再跑才报下一个。
- 有效参数时 stdout 只有 `Done. Made 37203 targets from 5015 files in 8458ms`，stderr 空，无 WARNING，正常输出不会被误判。
- 真树对 args.gn 里 80+ 个 `web0_*` 参数零警告：`root_extra_deps` 把 `//web0:web0` 拉进图，`embed/web0.gni` 的 declare_args 在 gen 时生效，旧实现为 `gn args --list` 准备的 `web0_*` 豁免在新口径下不再需要，一并删除。

#### 改法

- `script/lib/gnRun.js`：删掉 `gnNameLi` 与 `gn args --list` 进程。`gnVerify(out_dir, text, src_dir)` 只 spawn 一次 `gn gen`：无 `gn` 或无源码树返回 `[0, '']`；退出码非 0 走既有 `gnErrText`；成功时 `badArgOf` 按 `WARNING at build arg file …:(行号):…Build argument has no effect` 收集行号，回查本次写出的 `args.gn` 取参数名，报 `[ERR_GN, 名字…]`（join `', '`）。卡片原文说警告在 stderr，实测在 stdout，`cmdRun` 本就合并两路输出，读合并输出即可。
- `script/build.test.js`：gn 替身改为「gen 成功并记录调用」，ninja 测试断言 `gn_call` 恰为一次 `gen <key_dir>`，dry run 测试断言无 `gn_call`。
- `script/gnGen.test.js`：替身按实测格式发 WARNING（行号由 `grep -n` 从 args.gn 取，`!行号` 前缀则按指定行号发），断言 `called` 只有一次 spawn；单名报 `[5, '✗ [5] is_official_build (gn names one undeclared argument a generation, fix it and run again for the next)\n']`，两名 join `', '`；`gn args --list` 的替身与 `web0_*` 豁免用例删除，ERROR 文本提取用例原样保留。

#### 测试清单

- `bun test --path-ignore-patterns='engine/**' script/build.test.js script/gnGen.test.js`：30 pass / 0 fail。
- `bun test --path-ignore-patterns='engine/**'`：169 pass / 0 fail。
- `./test.sh`：bun test 169 pass / 0 fail；cargo nextest 341 个测试 338 过、3 个 `web0_plugin_derive::fast_compile`（rustc 编译测试）在系统高负载下撞上默认 60s slow-timeout，`--profile ci`（300s）单独复跑 3 个全过，负载假象，与本次 JS 改动无关。
- `bun tool/issuePlanCheck.js` 0 错误，`bun tool/issueRefCheck.js` bad 0，`bun tool/featureMatrixCheck.js` 0 错误。
- `bun fmt --check` 对三个改动文件通过。
- `bun script/build.js`（真实、默认目标）：退出码 0，输出末尾 `[0/1] Regenerating ninja files` + `ninja: no work to do.`。
- 文档口径：全仓（根 README、i18n/zh/README.md、script/ 下文档）搜 `gn args --list` 与「两次生成」，除本卡与 `script/lib/gnRun.js` 旧注释外无出处；README 的退出码 5 描述（报错取 `gn` 输出里出错的那几行）在新实现下仍成立，文档未改。

#### 审查修订（2026-12-17）

1. `badArgOf` 的静默放行：回查失败原有两种形态——行号越界时 `line_li[行号-1]` 是 undefined，`.match` 抛 TypeError，且 `build.js`（报 `[8]`）与 `gnGen.js`（报 `[5]`）两个入口的退出码不一致；`args.gn` 那行不是 `名字 = ` 形态（手写缩进、`foo=true` 无空格）时返回 `[]`，gn 明确警告了却被当成没有坏参数，构建照常往下走。改为 `?.` 回查，查不上就把 gn 的警告行原文当坏参数文本返回——`gn gen` 对未声明参数是警告后按未指定处理、退出码 0，每条 WARNING 都必须拦下，兜底分支随之消失。
2. `script/gnGen.test.js` 补两个回查失败用例：替身的 `forget` 支持 `!行号` 前缀（`grep -n` 查无此名会发出 `::` 后没有数字的残缺 WARNING，匹配不上正则，测不到回查失败）；`!1` 指向首行注释（行格式不符）、`!99999` 行号越界，都断言退出 5 且报错文本含 gn 的警告原文行。两用例在旧代码上分别以「退出 0 静默放行」「报 `undefined is not an object`」挂掉，改后通过。
3. `gn gen` 一次只报一个未声明参数，报错只有一行 `✗ [5] 名字`，用户修完再跑又撞出下一个。`gnVerify` 的坏参数文本后附提示 `(gn names one undeclared argument a generation, fix it and run again for the next)`，替身两名 join 的断言同步。

#### 耗时与负载

`time bun script/gnGen.js`（非 dry，默认构建 `160.0.8195.35-aarch64-apple-darwin-9b9d4e316b28`，确认无客户端在跑）：

- 改前，1 分钟负载 12–14 的窗口：6.06 / 4.55 / 5.90 s（user 20.5 / 18.5 / 21.4 s）。
- 测改后时系统负载涨到几十（Spotlight 等系统进程，非本项目构建），改用同一负载窗口交错 A/B（git stash 切换改前/改后，1 分钟负载 34–37）：
  - 改前：6.82 / 6.56 / 7.98 s（user 21.6 / 21.7 / 22.1 s）；
  - 改后：6.00 / 3.33 / 3.17 s（user 17.0 / 14.7 / 14.2 s），随后负载 ~25 时补测 3.33 / 3.89 s。
- 结论：同负载窗口下改后墙钟 3.2–3.3 s，约为改前 6.6–8.0 s 的 46%，GN 段约减半。改后首跑 6.00 s 偏高，属交错窗口的负载扰动；另有一组改后数据在 1 分钟负载 ~50 时测得 9.30 / 9.65 / 9.41 s，是系统级负载抬高墙钟，不与负载 ~12 的改前数比较。
