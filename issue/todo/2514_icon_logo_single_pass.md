# 2514 icon 的 Logo 单趟直渲，删死访问器

目标包: web0_icon
目标文件: ./crate/tool/icon/src/product.rs, ./crate/tool/icon/src/svg.rs, ./crate/tool/icon/tests/icon.rs
前置依赖: 2104

## 一、闭环目标

`draw` 对 Logo 先按帧的短边或长边渲一张方形中间图，再用 `fit` 往整张画布上合成一遍：两趟全像素工作加一份中间缓冲。xxxhdpi 的手机启动图（1920×3200）先渲 3.69M 像素再合成 6.14M 像素；Cover 的 dmg 背景（1320×800）渲出的方形图有四成多的列被裁掉；Windows 侧栏图（164×314）只留一半。2104 把 `fit` 收成了交集行合成，方形渲染加二次合成的结构成本还在。

## 二、核心设计与规范要求

1. Logo 不再经过 `scaled` 与 `fit`：直接按帧建画布、填底色，把裁剪框到帧的变换（缩放取 `fit` 同式的 min 或 max）交给 resvg 单趟渲进帧。PNG 路径保留缩放加合成。
2. 验收口径：resvg 的合成与 `over()` 的整数舍入不同，不以「与旧输出逐字节一致」验收。先与现实现对拍，标准 logo 全帧逐像素差不超过 1/255，再固化新金标。同一输入两次渲出同一字节的用例保持通过。
3. `Look` 的 `crop`、`pad`、`bg`、`radius`、`is_opaque` 五个公共访问器全仓只有自己的单测在用，删掉方法与对应断言，内部照旧直读字段。开工时核对 1407 是否需要读回，需要时以公开字段补回，不留投机的接口。

## 三、测试

- `cargo test -p web0_icon` 全绿，含对拍用例与新的金标。
- 三个场景的渲染墙钟对比写进实现记录。

## 四、相对参考路径

- ./crate/tool/icon/src/product.rs:113
- ./crate/tool/icon/src/product.rs:169
- ./crate/tool/icon/src/product.rs:206
- ./crate/tool/icon/src/svg.rs:92
- ./crate/tool/icon/src/svg.rs:264
- ./crate/tool/icon/tests/icon.rs:636

## 五、验收标准与执行命令

- `cargo test -p web0_icon`、`./test.sh`、`./sh/clippy.sh` 全过。
- 少一次整幅 blit 与一份中间缓冲；各场景的像素工作量下降写进实现记录。
