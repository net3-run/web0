# 0102 规划与特性矩阵校验工具

目标包: tool
目标文件: ./tool/issueCard.js, ./tool/issuePlanCheck.js, ./tool/issueRefCheck.js, ./tool/featureMatrixCheck.js, ./tool/check.test.js, ./tool/lib/repo.js, ./test.sh
前置依赖: 0101

## 一、闭环目标

提供三个检查脚本，把规划文档、参考路径与 Rust 特性表锁在一起：卡片编号与结构合法，依赖成环即报错，参考行号不越界，三个 `Cargo.toml` 与 `issue/index.md` 的特性表一致。三个脚本都以 `../reweb/tool/` 的同名工具为底本。

## 二、核心设计与规范要求

1. `tool/issueCard.js` 是共用模块：扫描 `todo/`、`ing/`、`done/`、`reviewed/` 四个状态目录下的 `<PP_主题>/PPMM_*.md`，解析标题、头部三行与章节，并解析 Markdown 表格。
2. `tool/issuePlanCheck.js`：
   - 文件名编号四位且前两位等于工期目录编号，标题以 `# PPMM ` 开头，编号全局唯一。
   - 头部依次是 `目标包:`、`目标文件:`、`前置依赖:` 三行，正文五章的标题与顺序固定。
   - 前置依赖必须指向存在的卡片，依赖图无环，用深度优先三色标记判定。
   - 汇总表校验：`issue/todo/README.md` 的工期表夹在 `<!-- plan:phase start -->` 与 `<!-- plan:phase end -->` 之间，每行的卡数与四个状态计数等于实际扫描结果；各工期 README 的卡片表覆盖该工期全部卡片，`前置依赖` 列与卡片头部一致，链接能解析到卡片当前位置。
3. `tool/issueRefCheck.js`：扫描 `issue/` 下全部 Markdown，校验反引号里以 `./` 或 `../` 开头的路径与相对链接。`../` 开头的引用指向参考检出，缺失或行号越界即报错；`./` 开头的路径是卡片将要创建的文件，记为待建，`-s` 严格模式下升级为错误。行号支持 `:N` 与 `:N-M` 两种写法，带尖括号或星号的占位路径跳过。
4. `tool/featureMatrixCheck.js`：
   - 解析 `issue/index.md` 中 `<!-- feature:start -->` 与 `<!-- preset:start -->` 两张表，取全部特性名与预设成员。
   - 三个 `Cargo.toml` 的特性集合必须等于“特性表 ∪ 预设”；`default` 只含 `static`。
   - 特性图同构：上层包的每个特性等于 `<下层包名>/<特性名>` 加上与 `blink-sys` 相同的蕴含成员；下层依赖尚未引入时不允许出现转发项。
   - 层次方向：`blink-sys` 不依赖工作区成员，`blink-view` 只依赖 `blink-sys`，`tauri-runtime-blink` 只依赖 `blink-view`。
   - 预设成员与预设表一致；预设不含 `jit`、`dynamic`；特性表 `负责卡` 列的编号全部存在。
   - `--build` 追加 0101 的 `cargo check` 矩阵。
5. `./test.sh` 在 `cargo nextest run` 之前先跑 `bun test`，JS 测试从此进默认门禁。
6. 全程遵守 `./skill/js.md`：`#!/usr/bin/env -S bun`、`import.meta.dirname`、`@1-/read`、箭头函数、合并 `const`、列表 `_li` 后缀；错误用 `[错误码, ...数据]` 元组，错误码是数值常量。

## 三、测试

- `tool/check.test.js` 用临时目录构造夹具，覆盖四种用例：合法规划通过；环形依赖被报出；参考行号越界被报出；特性漏透传与未登记特性被报出。

## 四、相对参考路径

- `../reweb/tool/issuePlanCheck.js`
- `../reweb/tool/issueRefCheck.js`

## 五、验收标准与执行命令

- `bun test tool/`、`bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`、`bun tool/featureMatrixCheck.js` 全部退出码为 `0`。
- `./test.sh` 全绿。
