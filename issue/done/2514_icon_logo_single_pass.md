# 2514 icon 的 Logo 单趟直渲，删死访问器

目标包: web0_icon
目标文件: ./crate/tool/icon/src/product.rs, ./crate/tool/icon/src/svg.rs, ./crate/tool/icon/tests/icon.rs
前置依赖: 2104

## 一、闭环目标

`draw` 对 Logo 先按帧的短边或长边渲一张方形中间图，再用 `fit` 往整张画布上合成一遍：两趟全像素工作加一份中间缓冲。xxxhdpi 的手机启动图（1920×3200）先渲 3.69M 像素再合成 6.14M 像素；Cover 的 dmg 背景（1320×800）渲出的方形图有四成多的列被裁掉；Windows 侧栏图（164×314）只留一半。2104 把 `fit` 收成了交集行合成，方形渲染加二次合成的结构成本还在。

## 二、核心设计与规范要求

1. Logo 不再经过 `scaled` 与 `fit`：直接按帧建画布、填底色，把裁剪框到帧的变换交给 resvg 单趟渲进帧。缩放与旧两趟逐式相同：以方边算（Contain 取帧的短边，Cover 取帧的长边），不按两条帧边分别取比——否则竖长帧配竖长的裁剪框时图形会溢出方形，溢出的行逃过收尾趟；方形裁剪框下它与 `fit` 同式的 min 或 max 同值。渲染裁到裁剪框（`icon_crop` 的口径是只渲染这一框）：resvg 的渲染入口不带裁剪，渲染后把框外的图形抹回底色：越没越过在用户坐标里判断，容差取画布边长的 2^-22（容得住 `auto_trim` 的浮点往返，与缩放无关）；图形没有越过的边不碰；越过的边上跨框边的那一列像素按落在框内的比例向底色混合，等同裁剪在该像素上的近似；图形整体落在框的某一侧之外时，那一条边连跨框边的像素一起抹净。越出量小于容差的当作没越出，留存的框外内容不超过容差乘缩放，常规裁剪框下远低于栅格化的 1/4 像素量化。PNG 路径保留缩放加合成。
2. 验收口径：resvg 的合成与 `over()` 的整数舍入不同，不以「与旧输出逐字节一致」验收。先与现实现对拍，再固化新金标。对拍的界限（2026-12-16 实测定）：图形不越裁剪框的 logo（满幅、`icon_trim` 出的框都是）在不越画布边的帧上逐字节一致；图形越过画布边的 Cover 帧，差异只落在被裁的那条画布边上，premultiplied 覆盖度差最大 30/255——tiny-skia 0.11.4 对越界路径先在画布边钳制再光栅化，被裁弧周边的抗锯齿覆盖度随之改变，单趟直渲里避不开（原先拟的「全帧不超过 1/255」对这类帧不可达）。图形越出裁剪框的（用户自己写的 `icon_crop`），框外不再出现，这是与旧输出的有意差别：旧实现会把框外、方形之内的内容画出来。同一输入两次渲出同一字节的用例保持通过。
3. `Look` 的 `crop`、`pad`、`bg`、`radius`、`is_opaque` 五个公共访问器全仓只有自己的单测在用，删掉方法与对应断言，内部照旧直读字段。开工时核对 1407 是否需要读回，需要时以公开字段补回，不留投机的接口。

## 三、测试

- `cargo test -p web0_icon` 全绿，含对拍用例与新的金标。
- 三个场景的渲染墙钟对比写进实现记录。

## 四、相对参考路径

- ./crate/tool/icon/src/product.rs:181
- ./crate/tool/icon/src/svg.rs:292
- ./crate/tool/icon/src/svg.rs:322
- ./crate/tool/icon/src/svg.rs:464
- ./crate/tool/icon/tests/icon.rs:711

## 五、验收标准与执行命令

- `cargo test -p web0_icon`、`./test.sh`、`./sh/clippy.sh` 全过。
- 少一次整幅 blit 与一份中间缓冲；各场景的像素工作量下降写进实现记录。

### 实现记录（2026-12-16 起，12-17 三轮按审查修订）

#### 改法摘要

- `svg.rs`：
  - 新增 `Logo::render_frame`（svg.rs:261）：Logo 单趟直渲。按帧建 Pixmap 画布，先铺 `Frame.bg`，再把 `look.bg` 的方形（fit 的 min/max 边，截断居中，摆位与旧 `fit` 的 i64 截断一致）做精确矩形填充（`fill_square`，svg.rs:408；`look.bg` 恒不透明，覆盖式），resvg 以单一变换把裁剪框渲进帧；渲后 `wipe_margin`（svg.rs:479）把框外的图形抹回底色（见下；抹除的八个量收进 `Wipe` 上下文结构体，svg.rs:458，字段 `pub(crate)` 直接曝光、画布以 `&mut Pixmap` 字段借用，一次构造传入，避免越过 clippy 的参数数上限），最后 `finish`（svg.rs:624）只走方形的行：拉直 alpha、按 `Corner`（svg.rs:608，中心 + 半边 + 角弧，字段直接公开、无构造包装）切圆角，并把每个像素 `over(frame.bg)`——旧 `fit` 的合成融合进收尾趟，无第二次整幅 blit，无中间方图缓冲。方边折进变换平移处注明舍入至多一个 ulp 的亚像素相位（svg.rs:296-298）。
  - 缩放与旧两趟逐式相同（svg.rs:291-292）：`inner = side × (1 − 2·pad)`、`scale = min(inner / box_w, inner / box_h)`，`side` 为 fit 的方边（Contain 短边、Cover 长边）——与旧 `render` 的两行逐浮点步相同，画出框恒在方形内，非方形框不再溢出方形。方形裁剪框下与按两条帧边取比的写法同值（先乘后除次序一致），此前固化的逐字节一致不受影响。
  - 裁到裁剪框（svg.rs:343 调 `wipe_margin`，svg.rs:479）：resvg 0.46 的 `render` 只有 transform + 画布，无渲染期 clip rect 的公开入口，故渲后抹除。越框的判断在**用户坐标域**（svg.rs:322-334）：`drawing.left() < left − slack` 等四式，`slack = 画布边长 × SLACK_SHARE`（svg.rs:322，份额常量 `2^-22` 在 svg.rs:351-353），只随画布尺寸走、与帧的缩放无关——`auto_trim` 的 share 经 f32 往返的误差发生在用户域（约一两个 ulp），像素域的容差会被大缩放（如 1920 帧 × 84.48）放大而失效。判定越出的边：框外的整像素抹回底色——方形之内抹回 `look.bg`（`None` 则清透明），画布之内、方形之外抹回 `Frame.bg`（`None` 则清透明；这部分的行收尾趟不走，留图形会成未处理的原始 premultiplied 字节）；图形**跨过**这条边（另一侧也有图形，svg.rs:325-334 的 span_li）时，跨框边的那一列（行）像素**不抹**，premultiplied 域里按落在框内的比例向底色混合（`mix_pixel`，svg.rs:447：`p' = f·p + (1−f)·base`，f 为像素在框内的宽度份额），等同裁剪在该像素上的近似，角落像素两条边各混一次；图形整体在框一侧之外时（不跨过），跨框边像素并入整抹带——它只含框外内容与不超过容差乘缩放的框内边缘份额，不留别的。抹除范围被图形包围盒界定：图形不越框的 logo（满幅、`auto_trim` 的框）零写入。旧实现框外、方形之内的内容会泄进产物，本次按文档口径「只渲染这一框」收干净。
  - `render`（svg.rs:240）改为委托 `render_frame(look, side, side, false, None, opaque)`，五平台方图与托盘路径语义不变。
  - `over` 从 product.rs 移入 svg.rs（svg.rs:566）供 `fit` 与 `finish` 共用；`straight`/`finish_kernel` 增加「方形之外不切角」界限与「方形行之外不走」的行界；填充行辅助按命名规范为 `paint_row_li`（svg.rs:389）。
  - 删除 `Look` 的五个公共访问器 `crop`/`pad`/`bg`/`radius`/`is_opaque` 与对应断言。开工时以 `./search.sh` 与全仓 grep 复核：`template/`、`crate/tool/cli`、`crate/tool/cfg`、`app/` 均无引用（cfg 仅注释提到 `Look::new` 的边距口径），1407 无需读回；字段保持 `pub(crate)` 内部直读。radius 夹取（7.0 → 1.0）补回 key 字节断言（svg.rs 单测）。
- `product.rs`：`draw`（product.rs:181）分流，`Art::Logo` 走 `render_frame`（product.rs:188），`Art::Png` 保留 `scaled` + `fit` 的缩放合成；`scaled`（product.rs:115）收成 PNG 专用（删 Logo 分支与 look 参数）。`Fit`/`Frame` 不动，`svg.rs` 以布尔参数表达 cover，不反向依赖 product。`Frame.bg` 注明口径（product.rs:39-41）：logo 路径在拉直后的像素上铺底色，底色不透明或为空才能保持原样，半透明底色只适合 PNG 路径（仓内调用本就全为不透明或空）。
- `error.rs`：`Error::Pixmap(u32)` 改 `Pixmap(u32, u32)`（error.rs:29），帧非方形时错误文本仍正确。
- 文档：`README.md`、`i18n/zh/README.md` 删去访问器一句、渲染一句补「框以外的图形抹回底色」，README.mdt 重新生成比对一致。

#### 对拍结果（与现实现对拍，标准 logo = 测试中的圆形 logo）

- 对拍用例保留并重写：`the_logo_in_the_frame_is_the_two_pass_within_a_cut_arc`（tests/icon.rs:711），参考实现 = **真旧两趟**，在测试内以 resvg 复现旧方图渲染、直通化与切角（`old_square`，tests/icon.rs:921）再接 `plain_fit` 逐像素 `over`——`Logo::render` 现在同走单趟与抹除，以其作参考会与单趟互相污染。tests/icon.rs:711 与 :784 两条以 `old_square` 为参考（含 :711 内 looked、looked-cover 两帧），:980 的满幅对拍同为 `old_square` 参考；它们此前的有效性依赖「logo 包围盒内缩、四边不越框、抹除零写入」与旧两趟碰巧同值，换参考后不再依赖这一巧合。:864、:898 是行为断言，不以它为参考。理由：卡片 三 明言「含对拍用例与新的金标」；「金标」即测试内固化的精确断言值。
- 量纲：比较 premultiplied 像素（tests/icon.rs:700）。直通 alpha 下低覆盖像素的色道会因一个覆盖步摆动上百，覆盖度才是栅格化偏差的量纲。
- 方形裁剪框：绘图不越画布边的帧（三个 Contain 帧、look 帧含圆角与底色、方形 Cover 帧含 `frame.bg` 与切角）**逐字节一致，差 0/255**——单趟的缩放、亚像素相位、resvg 合成、切角与 `over` 融合全部与旧实现同值。
- 非方形裁剪框（`a_box_that_is_not_square_is_the_two_pass_within_the_square`，tests/icon.rs:784，MARK 点阵 logo）：竖框 × 竖长 Contain 帧（16×48）、横框 × 横长 Contain 帧（48×16）、非方形框 × Cover 帧（16×32），三组与两趟参考**逐字节一致**。
- 紧贴框（`a_logo_that_fills_its_box_keeps_its_edge_pixels`，tests/icon.rs:980）：满幅 logo（包围盒 = 框，pad 0.06，框边非整对齐）× 四档帧（16×16、32×20、20×32、Cover 32×24），与真旧两趟参考逐字节一致。
- `auto_trim` × 大缩放（`an_auto_trim_box_on_a_large_frame_keeps_its_edge_pixels`，tests/icon.rs:864）：1000 画布上 20×20 的点，`auto_trim` 出的框 share 经 f32 往返（x = 254 处 +1.53e-5 用户单位），1920 帧 scale ≈ 84.48 放大到像素域 1.29e-3 px；像素域容差 1e-3 容不住，误判越框后跨框列被按 f 混合调暗，**修复前红**；判断挪回用户域（slack 2.38e-4 用户单位容住往返）后与真旧两趟参考逐字节一致。
- 单侧泄漏（`a_drawing_on_one_side_of_the_box_is_wiped_whole`，tests/icon.rs:898）：图形整体在框左缘之外、端点落进跨框像素（图形 [5.2, 8.1]、框左缘 8.3）——修复前混合仍按 f 留存纯框外内容（alpha 38）；加「图形跨过该边」守卫后跨框像素并入整抹带，全透明。
- 框外与跨框（`the_frame_keeps_the_pixels_of_the_box_alone`，tests/icon.rs:828）：红点在框内整保、框内 AA 边缘像素为栅格化自身量化值、跨框边像素按 0.6 份额混出 **`[0, 255, 0, 153]`**（手算值：满绿 premultiplied 按份留 0.6、直通后 alpha 153、色道回满）、框外与方形外全透明；无抹除与整像素抹除两版实现下均红。
- 越边帧（Cover 且图形越过画布边）：tiny-skia 0.11.4 对越界路径在画布边钳制后再光栅化，被裁的弧及其周边 AA 像素的覆盖度与完整渲染不同（over-x 8×12 中 12/96 像素）。实测最差覆盖度偏差：over-x / over-y 16/255，background（10×33 浅弧）30/255。**「全帧逐像素差不超过 1/255」对 Cover 帧不可达**：差异不在 resvg 与 `over()` 的舍入（合成算术逐字节同值），而在栅格化器对裁剪路径的固有行为；单趟内无法避免，除非仅为 Cover 保留方图中间缓冲（与「少一份中间缓冲」相悖，未采用）。已按实测值固化界限。
- 栅格化事实：tiny-skia 0.11.4 的 `path_aa` 横向覆盖度按 1/4 像素栅格量化（`SUPERSAMPLE_SHIFT = 2`，`src/scan/path_aa.rs:21`），每条采样行的 alpha 只能取 16 的倍数：几何覆盖 0.8 实际渲成 3/4 → premultiplied 192，直通化后 g = 255、a = 192——STRAY 用例里 (23,10) 的 192 来自这里，不是 204。角落像素被列、行各混一次，精确算术下等于 `fx·fy` 单次混合，但两次舍入可差 ±1/255。
- 金标：仓库无金标文件；既有逐像素精确断言（BMP 字节、圆心颜色、模板 alpha、ico DIB 等）全部保持通过，即输出除被裁边界的 AA 与框外泄漏（本次按口径清除）外与旧实现同值，金标 0 个文件改动。`a_set_drawn_twice_rasters_to_the_same_bytes` 保持通过。

#### 三场景墙钟（release，`Instant` 计 `draw`，12 次取最小；机器高负载；临时 `#[ignore]` 基准已删；三场景图形均在框内，抹除零写入，下表不受 B1/C1 修订影响）

| 场景 | 改前 | 改后 | 比 |
| --- | --- | --- | --- |
| xxxhdpi 手机启动图 1920×3200，Contain（pad 0.06） | 7.95ms | 4.63ms | 1.7× |
| Cover 的 dmg 背景 1320×800 | 2.85ms | 1.26ms | 2.3× |
| Windows 侧栏图 164×314，Cover | 218µs | 99µs | 2.2× |

像素工作量（栅格画布 + 收尾趟 + 合成趟）：

- 1920×3200 Contain：3.69M（渲）+ 3.69M（收尾）+ 6.14M（fit）= 13.52M → 6.14M（帧画布）+ 3.69M（收尾只走方形行）= 9.83M；并少一次 3.69M 方图缓冲的分配与一次整幅 blit。
- 1320×800 Cover：1.74M + 1.74M + 1.06M = 4.54M → 1.06M + 1.06M = 2.11M（−53%）；旧路径方图约四成的行被裁掉，不再渲染。
- 164×314 Cover：98.6K + 98.6K + 51.5K = 249K → 103K（−58%）；旧路径方图约一半不再渲染。

#### 门禁

- `cargo nextest run -p web0_icon`：29 通过 / 0 失败。
- `./test.sh`：bun 150 通过，workspace nextest 339/339 通过（exit 0，`app/sysinfo` 当前也全绿）。
- `./sh/clippy.sh`：exit 0，未改动任何文件。
- `cargo +nightly fmt --check -p web0_icon`：通过。

