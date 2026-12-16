# 2515 gnVerify 单次 GN 生成

目标包: script
目标文件: ./script/lib/gnRun.js, ./script/build.test.js, ./script/gnGen.test.js
前置依赖: 无

## 一、闭环目标

每次非 dry-run 的 `bun script/build.js` 或 `gnGen.js` 都执行两次完整生成：`gn gen` 写输出目录之后，再跑 `gn args --list`，只为拿到 GN 声明的参数名。这棵树有 5031 个构建文件、37,511 个目标，一次 `gn gen` 数十秒，第二次把 GN 阶段的墙钟翻倍。GN 在 `gn gen` 时本就会对 `args.gn` 里不声明的参数发出警告，第二次生成是多余的。

## 二、核心设计与规范要求

1. 删掉 `gn args --list` 进程。`gnVerify` 改为读 `gn gen` 的 stderr：出现「Build argument has no effect」警告时，按警告里的行号回查本次刚写出的 `args.gn` 取参数名，报参数错误；出现 ERROR 走既有的错误文本提取。
2. 开工第一步在真树上实测一次 `gn gen` 对无效参数的 stderr 格式，把实测输出贴进实现记录。`engine/src/.gn` 的注释只是间接佐证。
3. `build.test.js` 的 gn 替身跟着改：一次非 dry run 只 spawn 一次 `gn`。

## 三、测试

- `bun test script/build.test.js script/gnGen.test.js` 全过。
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
