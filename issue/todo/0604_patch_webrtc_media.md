# 0604 WebRTC、媒体与语音原子裁剪 patch/blinkMedia.js

目标包: patch
目标文件: ./patch/rule/blinkMedia.js, ./patch/lib/ruleRegistry.js
前置依赖: 0201, 0402

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：八个模块与 media 参数都要链接验证。

- 前提核对：八个模块都在 `sub_modules`；`media_use_ffmpeg` 的断言是 `assert(!media_use_ffmpeg || media_use_symphonia_decoder)`，`media_use_symphonia_decoder = media_use_symphonia`（`media/media_options.gni`）；`media_use_libvpx`、`enable_ffmpeg_video_decoders`、`enable_libaom` 存在；`//third_party/libvpx` 由 `modules/mediarecorder/BUILD.gn` 无条件依赖。
- 前提核对：`is_p2p_enabled` 声明在 `services/network/public/cpp/features.gni`，`services/network/public/mojom/BUILD.gn` 只在它开时生成 `p2p.mojom-blink`，`third_party/blink/renderer/platform/p2p/socket_dispatcher.h` 无条件 include——卡的结论成立。
- 已修：`./patch/blinkMedia.js` → `./patch/rule/blinkMedia.js`，补 registry 登记；第 8 条与第 3 条重复的 vpx/h264 说明合并到第 8 条，条目按「模块与参数 → 元素/胶水」排列。
- 已修：`media-audio`/`media-video` 的参数映射已在 `script/lib/featureTable.js` 落地；「实测少 204 个目标文件」这类不可复算数字移出验收，只留在 `issue/baseline_mac.md` 的归档里。
- 结论：前提成立，路径已修。

## 一、闭环目标

`patch/rule/blinkMedia.js` 拆 `webrtc`、`web-audio`、`media-audio`、`media-video`、`media-capture`、`media-recorder`、`webcodecs`、`speech` 八个特性。采集、录制与编解码是播放之外的独立能力，此前要么捆在 `webrtc` 里，要么无人负责。161 已删除 `enable_webrtc` 与 `enable_web_speech` 参数：WebRTC 只能从 Blink modules 静态列表与 IDL 清单剔除，speech 的 Blink 模块、content 合成后端与 media 识别 mojom 全部无条件编译。

## 二、核心设计与规范要求

1. `webrtc`：上游没有 `enable_webrtc`，libwebrtc 经 Blink 的 peerconnection 模块与 `content/browser`、`content/renderer` 的胶水进图，1193 个目标文件全靠补丁：`sub_modules` 过滤 peerconnection 与 webrtc 两个模块，IDL 清单同步删行；特性表里 `webrtc` 蕴含 `media-capture`、`media-audio` 与 `media-video`。Blink 侧裁完后若 `//third_party/webrtc` 仍被 content/renderer 的 RTC 胶水拉进链接图，追加同类规则，验收以符号检查为准。
2. `web-audio`：`sub_modules` 过滤 webaudio；platform/audio 中仅 WebAudio 消费的节点图源码，在链接符号确认后追加规则，不进首批。
3. `media-audio` / `media-video`：走 media 层参数而非 Blink 元素。`media-audio` 关 `media_use_ffmpeg` 与 `media_use_symphonia`：`media/media_options.gni:213` 断言 FFmpeg 离不开 Symphonia 解码器，而解码器从 `media_use_symphonia` 推导。`media-video` 关 `media_use_libvpx`、`enable_ffmpeg_video_decoders` 与 `enable_libaom`：前一个的解码器开关不随 `media_use_ffmpeg` 推导，后一个是 media、WebCodecs 与 WebRTC 共用的 AV1 编码器，实测少 204 个目标文件。五条已落地（2026-12-08）；`HTMLMediaElement` 元素层保留、解码管线剔除，剩下的归补丁。`//third_party/libvpx` 还被 Blink 的 `mediarecorder` 模块无条件依赖，参数摘不掉它（255 个目标文件）。`media-proprietary`（0402）依赖 `media-audio`，`ffmpeg_branding = "Chromium"` 与 `proprietary_codecs` 互斥。
   `is_p2p_enabled = false` 不能单独设（2026-12-08 实测）：它通过 `gn gen`，构建却失败。网络服务只在它开着时生成 `p2p.mojom-blink.h`（`services/network/public/mojom/BUILD.gn`），Blink platform 的 `socket_dispatcher.h` 无条件包含这个头。要等补丁把 `third_party/blink/renderer/platform/p2p` 的源文件包进 `web0_webrtc`，这个参数才能跟着关。
4. `speech`：`sub_modules` 过滤 speech；content/browser 的 speech sources（speech_synthesis_impl 等）与 media mojom `web_speech_recognition` 用 `wrapGuard` 包 `web0_speech`。不存在 `enable_web_speech`，不得引用。
5. `media-capture`：`sub_modules` 过滤 mediastream、imagecapture、mediacapturefromelement，`content/browser/media` 的采集段与 `//services/video_capture` 用 `wrapGuard` 包 `web0_media_capture`。摄像头与麦克风不经过 WebRTC 也用得上，扫码、拍照、录音都靠它，所以从 `webrtc` 里拆出来；依赖 `media-audio` 与 `media-video`。
6. `media-recorder`：`sub_modules` 过滤 mediarecorder，content/browser 的编码管线随之收走；录的是 `media-capture` 的流，依赖它。
7. `webcodecs`：`sub_modules` 过滤 webcodecs。它直接使用音频与视频的解码、编码管线，依赖 `media-audio` 与 `media-video`。
8. 两个上游参数随特性走，不单列：`media_use_libvpx` 是 VP8 与 VP9 的软件解码，随 `media-video`；`media_use_openh264` 只是 WebRTC 的 H.264 软件编码器，随 `webrtc`。HEVC、杜比视界、AC3 与 EAC3 直通、HLS 解复用的上游默认值都以 `proprietary_codecs` 为前提，随 `media-proprietary`（0402）。Media Source 随 `media-video`，没有解码管线它没有意义。

## 三、测试

- `gnGen.test.js` 已覆盖落地的参数：关 `media-audio` 时 FFmpeg 与 Symphonia 同为 false，关 `media-video` 时 `enable_libaom` 为 false，开启时留给上游默认。
- 关 `webrtc`：`RTCPeerConnection` undefined，二进制无 `third_party/webrtc` 符号；关 `speech`：`speechSynthesis` undefined；关 `media-audio`/`media-video`：`<audio>`/`<video>` 元素存在但无解码输出，`AudioContext` 归 `web-audio` 开关管。
- 只开 `media-capture` 不开 `webrtc`：`getUserMedia` 可用而 `RTCPeerConnection` 为 undefined；关 `media-recorder` 时 `MediaRecorder` 为 undefined；关 `webcodecs` 时 `VideoDecoder` 为 undefined。
- 八特性组合编译链接通过，`bun patch.js --check` 通过。

## 四、相对参考路径

- `./engine/src/third_party/blink/renderer/modules/BUILD.gn`（`peerconnection`、`webrtc`、`webaudio`、`mediastream`、`imagecapture`、`mediacapturefromelement`、`mediarecorder`、`webcodecs`、`speech` 九个条目）
- `./engine/src/content/browser/BUILD.gn`（`//third_party/webrtc_overrides`、speech 源、media 采集段）
- `./engine/src/media/media_options.gni`（`media_use_ffmpeg`、`media_use_symphonia`、`media_use_libvpx`、`enable_ffmpeg_video_decoders`、`media_use_openh264` 与两条断言）
- `./engine/src/third_party/libaom/options.gni`（`enable_libaom`）
- `./engine/src/third_party/blink/renderer/modules/mediarecorder/BUILD.gn`（`//third_party/libvpx`）
- `./engine/src/services/network/public/cpp/features.gni`（`is_p2p_enabled`）
- `./engine/src/services/network/public/mojom/BUILD.gn`（`p2p.mojom-blink` 的生成条件）
- `./engine/src/third_party/blink/renderer/platform/p2p/socket_dispatcher.h`（无条件 include）
- `./engine/src/media/BUILD.gn`（`ENABLE_SYMPHONIA*` 与 `proprietary_codecs` 的断言）
- `./engine/src/media/mojo/mojom/BUILD.gn`（speech 识别 mojom）

## 五、验收标准与执行命令

- 关闭八特性的最小包与全开包体积差记录归档，组合编译无链接错误；`bun patch.js --check --root ./engine/src` 零漂移。
- 关 `webrtc`：`RTCPeerConnection` undefined，`nm -m .../web0 | rg '^.*webrtc::'` 为空；关 `speech`：`speechSynthesis` undefined；关 `media-audio`/`media-video`：`<audio>`/`<video>` 元素在但无解码输出。
- 只开 `media-capture` 不开 `webrtc`：`getUserMedia` 可用而 `RTCPeerConnection` 为 undefined；关 `media-recorder`/`webcodecs` 时 `MediaRecorder`/`VideoDecoder` 为 undefined。
