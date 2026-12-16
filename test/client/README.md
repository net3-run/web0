# 客户端夹具

不带 `test` 后缀，`bun test` 不会扫到它们；要 dev 构建（`--features preset-full,jit,dev`）。spawn、按行切分、行等待、收尾阶梯与 RSS 读取在 `client_proc.mjs` 里共享；stderr 单独收，不与 stdout 行缓冲混排。

- `bun test/client/reload_fixture.mjs 10`：stdin `reload` 行触发热重启，10 轮计时。每轮 tick 带轮次 nonce：带旧 nonce 的 tick 一出现即失败（结构性，不靠时序）；旧 run 在预检成功处停机，测试模式下它的停机打出 module cache 统计行，这行之后不得再出现旧 tick（结构性）；`reload` 发出到这行之间的旧 tick 只记录不断言（时序性的：UI 线程繁忙时这条线能超过一个 tick 周期，能迟到的只有管道里的在途行）。计时只记录不断言。
- `bun test/client/bad_entry_fixture.mjs`：坏入口被预检拒收，旧 run 保留（拒收行之后还能等到新的 `tick:`），修好再 reload 成功。
- `bun test/client/interrupt_entry_fixture.mjs`：`reload` 落在旧 run 正在执行的 JS 上（顶层 `await null` 后约 3 秒忙循环）。场景一拒收：拒收行之后旧 run 的 tick 照常到达、客户端不退出（V8 的终止异常不可被 JS 捕获，入口 promise 不会被 reject，不会有迟到的 `Done`），修好再 reload 到新 run 的 `ready`；场景二放行：忙循环期间发好入口，预检过后旧 run 的 tick 不再回来、新 run 就绪。
- `bun test/client/mem_fixture.mjs`、`bun test/client/mem_nowin.mjs`：20 轮 RSS，前者带 `index.html` 窗口（量页面缓存），后者无窗口（量 isolate 侧）。

`WEB0_APP`、`WEB0_SITE` 环境变量换客户端与站点目录；各夹具默认各用一个站点目录，不共用。
