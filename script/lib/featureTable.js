// The single source from a feature to the Chromium build. Later cards
// extend `FEATURE_LI`, `PRESET_LI`, `IMPLY_LI` and `LINK_LI`;
// `tool/lib/featureCheck.js` keeps the feature and preset names equal to
// `issue/index.md`.
//
// An entry of `FEATURE_LI`:
//   feature      feature name
//   tier         TIER_* constant, where the switch lives
//   card_li      the cards that own the mapping, the 负责卡 column of the
//                feature matrix in issue/index.md
//   module       the patch module of a Tier B or Tier C feature
//   is_preset    the feature only groups other features, its members come
//                from `PRESET_LI` and it has no card
//   is_ios_ban   iOS refuses the feature at compile time
//   arg_li       upstream GN arguments, written in this order
//
// An argument is one of:
//   { name }            `name = <feature>` in both states
//   { name, neg: true } `name = !<feature>` in both states
//   { name, on }        `name = on` while the feature is on and the upstream
//                       default while it is off
//   { name, off }       `name = off` while the feature is off and the upstream
//                       default while it is on
// Any of them takes `no_os_li`, the `target_os` values that keep the upstream
// default because the platform compiles the capability differently there.
//
// An entry of `LINK_LI` names a rule across two features: while `feature`
// (or its absence, `neg`) meets `with`, its `arg_li` is written too.

export const TIER_CORE = 0, // `embed/` only, upstream is untouched
  TIER_A = 1, // an upstream `declare_args` argument
  TIER_B = 2, // a patch hands a hard coded value to `web0_*`
  TIER_C = 3, // a patch deep in Blink core, `//net` or Skia
  TIER_RUN = 4, // a policy of the embedding layer
  FEATURE_LI = [
    // Code generation for size: upstream takes -O2, this takes -Os for C++
    // and opt-level "s" for Rust, and drops the BigInt algorithms for numbers
    // of many limbs. Upstream ties the alloc token hardening to the same
    // argument, it goes with the size.
    {
      feature: 'opt-size',
      tier: TIER_A,
      card_li: ['0401'],
      arg_li: [
        { name: 'optimize_for_size' },
        { name: 'v8_advanced_bigint_algorithms', neg: true }
      ]
    },
    { feature: 'ext-res', tier: TIER_CORE, card_li: ['0404'] },
    {
      feature: 'intl-icu',
      tier: TIER_A,
      card_li: ['0403', '0704'],
      // Blink keeps ICU for its own text code, the flag drops it from V8.
      arg_li: [{ name: 'v8_enable_i18n_support' }]
    },
    {
      feature: 'temporal',
      tier: TIER_A,
      card_li: ['0403'],
      arg_li: [{ name: 'v8_enable_temporal_support' }]
    },
    // The single source of the V8 tiers: v8_jitless, Sparkplug, Maglev and
    // TurboFan derive from lite mode upstream and are never written here.
    {
      feature: 'jit',
      tier: TIER_A,
      card_li: ['0403', '0502'],
      is_ios_ban: true,
      arg_li: [{ name: 'v8_enable_lite_mode', neg: true }]
    },
    // The baseline tier keeps Sparkplug and drops TurboFan; Maglev follows
    // TurboFan upstream. Off, the upstream default derives from lite mode.
    {
      feature: 'jit-baseline',
      tier: TIER_A,
      card_li: ['0501'],
      arg_li: [{ name: 'v8_enable_turbofan', on: false }]
    },
    {
      feature: 'wasm',
      tier: TIER_A,
      card_li: ['0403', '0502'],
      arg_li: [{ name: 'v8_enable_webassembly' }]
    },
    {
      feature: 'devtools',
      tier: TIER_B,
      card_li: ['0606', '1501'],
      module: 'patch/rule/upstreamFlag.js'
    },
    // The page renders with no window on the screen: `--offscreen` and
    // `--screenshot` live in the client, upstream is untouched.
    { feature: 'offscreen', tier: TIER_CORE, card_li: ['1502'] },
    // The dev build of the client (2005): the stdin line protocol and the hot
    // restart of the startup script, all of it in embed/client. The engine
    // binary is the same either way, and `web0 dev` of 1407 drives the build
    // that carries the feature. Like `macos-private-api` it is in the skip
    // list of gnArg.js: the build key does not change with it.
    { feature: 'dev', tier: TIER_CORE, card_li: ['2005'] },
    { feature: 'net-http', tier: TIER_RUN, card_li: ['0701'] },
    {
      feature: 'http3-quic',
      tier: TIER_C,
      card_li: ['0701'],
      module: 'patch/rule/netTrim.js'
    },
    // The transport of //net only, the WebSocket API of Blink stays.
    // `enable_websockets = false` alone does not link: `net/BUILD.gn` keeps
    // the 13 files of `server/`, `http_server.cc` among them, inside the
    // flag, and `content/browser/devtools_http_handler.cc` uses
    // `net::HttpServer` unconditionally. The argument waits for a patch that
    // moves `server/` out of the conditional block.
    {
      feature: 'websocket',
      tier: TIER_A,
      card_li: ['0403'],
      arg_li: [{ name: 'enable_websockets' }]
    },
    // `is_p2p_enabled = false` does not build: Blink platform includes
    // `p2p.mojom-blink.h` in its socket dispatcher unconditionally, and the
    // network service generates that file only while the flag is on. The
    // argument joins the patch once the p2p sources of the platform go.
    {
      feature: 'webrtc',
      tier: TIER_B,
      card_li: ['0604'],
      module: 'patch/rule/blinkMedia.js'
    },
    // Upstream names the content filters after what is left out.
    {
      feature: 'brotli',
      tier: TIER_A,
      card_li: ['0403'],
      arg_li: [{ name: 'disable_brotli_filter', neg: true }]
    },
    {
      feature: 'zstd',
      tier: TIER_A,
      card_li: ['0403'],
      arg_li: [{ name: 'disable_zstd_filter', neg: true }]
    },
    // Web facing capabilities that 0401 first took for Chrome only
    // leftovers: Reporting API and NEL answer response headers, mDNS
    // resolves `.local` hosts, Kerberos is Negotiate authentication. All
    // three are `declare_args` and need `net-http`; `enable_mdns` is off on
    // Android upstream and `use_kerberos` everywhere but iOS, the two
    // arguments are written either way. `enable_reporting` follows
    // `use_blink`.
    {
      feature: 'mdns',
      tier: TIER_A,
      card_li: ['0405'],
      arg_li: [{ name: 'enable_mdns' }]
    },
    {
      feature: 'net-reporting',
      tier: TIER_A,
      card_li: ['0405'],
      arg_li: [{ name: 'enable_reporting' }]
    },
    {
      feature: 'kerberos',
      tier: TIER_A,
      card_li: ['0405'],
      arg_li: [{ name: 'use_kerberos', no_os_li: ['ios'] }]
    },
    {
      feature: 'img-png',
      tier: TIER_B,
      card_li: ['0601'],
      module: 'patch/rule/imgDecoder.js'
    },
    {
      feature: 'img-jpeg',
      tier: TIER_B,
      card_li: ['0601'],
      module: 'patch/rule/imgDecoder.js'
    },
    {
      feature: 'img-webp',
      tier: TIER_B,
      card_li: ['0601'],
      module: 'patch/rule/imgDecoder.js'
    },
    {
      feature: 'img-gif',
      tier: TIER_B,
      card_li: ['0601'],
      module: 'patch/rule/imgDecoder.js'
    },
    {
      feature: 'img-bmp',
      tier: TIER_B,
      card_li: ['0601'],
      module: 'patch/rule/imgDecoder.js'
    },
    {
      feature: 'img-ico',
      tier: TIER_B,
      card_li: ['0601'],
      module: 'patch/rule/imgDecoder.js'
    },
    // Both decoders are on upstream. `enable_dav1d_decoder` defaults to
    // `use_blink` in media/media_options.gni and `enable_av1_decoder`
    // follows it, the second is never written. `enable_jxl_decoder`
    // defaults to true in the renderer config of Blink. Off, the
    // image-decoders target drops `avif_image_decoder.cc` with crabbyavif,
    // and `jxl_image_decoder.cc` with jxl_rs.
    {
      feature: 'img-avif',
      tier: TIER_A,
      card_li: ['0402'],
      arg_li: [{ name: 'enable_dav1d_decoder' }]
    },
    {
      feature: 'img-jxl',
      tier: TIER_A,
      card_li: ['0402'],
      arg_li: [{ name: 'enable_jxl_decoder' }]
    },
    {
      feature: 'svg',
      tier: TIER_C,
      card_li: ['0702'],
      module: 'patch/rule/blinkSvg.js'
    },
    {
      feature: 'canvas2d',
      tier: TIER_C,
      card_li: ['0703'],
      module: 'patch/rule/blinkCanvas.js'
    },
    {
      feature: 'webgl',
      tier: TIER_B,
      card_li: ['0605'],
      module: 'patch/rule/blinkMisc.js'
    },
    {
      feature: 'webgpu',
      tier: TIER_B,
      card_li: ['0605'],
      module: 'patch/rule/blinkMisc.js'
    },
    // SwiftShader, the software fallback of the GPU stack. The desktop
    // platforms cannot switch it off without a patch, see
    // script/lib/baseGn.js; where upstream has it off the feature waits for
    // a switch as well.
    {
      feature: 'software-gpu',
      tier: TIER_A,
      card_li: ['0503']
    },
    // `enable_vr` is the one switch of the device VR buildflags; OpenXR,
    // Cardboard and ARCore only feed its default and are never written. iOS
    // never turns VR on, the platform default holds there.
    {
      feature: 'webxr',
      tier: TIER_A,
      card_li: ['0405'],
      arg_li: [{ name: 'enable_vr', no_os_li: ['ios'] }]
    },
    {
      feature: 'web-worker',
      tier: TIER_C,
      card_li: ['0705'],
      module: 'patch/rule/blinkCoreMisc.js'
    },
    {
      feature: 'shared-worker',
      tier: TIER_C,
      card_li: ['0705'],
      module: 'patch/rule/blinkCoreMisc.js'
    },
    {
      feature: 'service-worker',
      tier: TIER_B,
      card_li: ['0603'],
      module: 'patch/rule/blinkWorker.js'
    },
    {
      feature: 'storage-indexeddb',
      tier: TIER_B,
      card_li: ['0602'],
      module: 'patch/rule/blinkStorage.js'
    },
    {
      feature: 'storage-local',
      tier: TIER_B,
      card_li: ['0602'],
      module: 'patch/rule/blinkStorage.js'
    },
    {
      feature: 'storage-cookie',
      tier: TIER_B,
      card_li: ['0602'],
      module: 'patch/rule/blinkStorage.js'
    },
    {
      feature: 'storage-cache',
      tier: TIER_B,
      card_li: ['0602'],
      module: 'patch/rule/blinkStorage.js'
    },
    {
      feature: 'storage-opfs',
      tier: TIER_B,
      card_li: ['0602'],
      module: 'patch/rule/blinkStorage.js'
    },
    // The background tasks of a service worker, and the pages it may load
    // ahead: none of them is a switch upstream.
    {
      feature: 'push',
      tier: TIER_B,
      card_li: ['0607'],
      module: 'patch/rule/blinkIdentity.js'
    },
    {
      feature: 'background-sync',
      tier: TIER_B,
      card_li: ['0607'],
      module: 'patch/rule/blinkIdentity.js'
    },
    {
      feature: 'prerender',
      tier: TIER_B,
      card_li: ['0607'],
      module: 'patch/rule/blinkIdentity.js'
    },
    {
      feature: 'web-audio',
      tier: TIER_B,
      card_li: ['0604'],
      module: 'patch/rule/blinkMedia.js'
    },
    // Software demuxing and decoding of audio and of video is FFmpeg, the
    // audio codecs FFmpeg leaves out are Symphonia, and the VP8 and VP9
    // decoder is libvpx. The arguments take the engines out; the elements and
    // the Web Audio API of Blink stay until the patch runs. An assert of
    // upstream keeps FFmpeg on the Symphonia decoder, so both go together.
    {
      feature: 'media-audio',
      tier: TIER_B,
      card_li: ['0604'],
      module: 'patch/rule/blinkMedia.js',
      arg_li: [{ name: 'media_use_ffmpeg' }, { name: 'media_use_symphonia' }]
    },
    {
      feature: 'media-video',
      tier: TIER_B,
      card_li: ['0604'],
      module: 'patch/rule/blinkMedia.js',
      arg_li: [
        { name: 'media_use_libvpx' },
        // Android arm has the video decoders of FFmpeg off upstream.
        { name: 'enable_ffmpeg_video_decoders', off: false },
        // libaom is the AV1 encoder of media, of WebCodecs and of WebRTC.
        { name: 'enable_libaom', off: false }
      ]
    },
    // The two have to go together: `ffmpeg_branding` is declared by
    // third_party/ffmpeg, a DEPS repository, and the assert of media/BUILD.gn
    // rejects `proprietary_codecs && media_use_ffmpeg` under the Chromium
    // branding. Alone, the branding would add codecs the stack never uses.
    {
      feature: 'media-proprietary',
      tier: TIER_A,
      card_li: ['0402'],
      arg_li: [
        { name: 'proprietary_codecs' },
        { name: 'ffmpeg_branding', on: 'Chrome' }
      ]
    },
    // Capture, recording and codecs are three capabilities of their own
    // beside playback; WebRTC needs the first.
    {
      feature: 'media-capture',
      tier: TIER_B,
      card_li: ['0604'],
      module: 'patch/rule/blinkMedia.js'
    },
    {
      feature: 'media-recorder',
      tier: TIER_B,
      card_li: ['0604'],
      module: 'patch/rule/blinkMedia.js'
    },
    {
      feature: 'webcodecs',
      tier: TIER_B,
      card_li: ['0604'],
      module: 'patch/rule/blinkMedia.js'
    },
    // Neither has a working argument yet. `//pdf:pdf` is not in the
    // dependency graph of `//web0` at all: content never links PDFium, the
    // viewer is a plugin of the Chrome layer, so off is what a content build
    // is. `//pdf:buildflags` is a thin target that carries macros alone, it
    // enters the graph through
    // `components/signin/public/identity_manager`. `gn gen` parses chrome/
    // as well and its asserts fire on a desktop:
    // `chrome/browser/pdf/BUILD.gn` asserts `enable_pdf`, and the print
    // preview asserts `enable_print_preview`, which needs PDF. Both wait for
    // the patch on those asserts, see script/lib/baseGn.js. The switches
    // they derive (`enable_pdf_ink2`, `enable_pdf_save_to_drive`,
    // `enable_print_preview`, `enable_oop_printing`) are never written.
    // Upstream has PDF off on iOS and Android, printing off on iOS.
    {
      feature: 'pdf',
      tier: TIER_A,
      card_li: ['0402']
    },
    {
      feature: 'printing',
      tier: TIER_A,
      card_li: ['0402']
    },
    {
      feature: 'spellcheck',
      tier: TIER_B,
      card_li: ['0606'],
      module: 'patch/rule/upstreamFlag.js'
    },
    {
      feature: 'speech',
      tier: TIER_B,
      card_li: ['0604'],
      module: 'patch/rule/blinkMedia.js'
    },
    {
      feature: 'mathml',
      tier: TIER_C,
      card_li: ['0705'],
      module: 'patch/rule/blinkCoreMisc.js'
    },
    {
      feature: 'xslt',
      tier: TIER_C,
      card_li: ['0705'],
      module: 'patch/rule/blinkCoreMisc.js'
    },
    {
      feature: 'accessibility',
      tier: TIER_B,
      card_li: ['0605'],
      module: 'patch/rule/blinkMisc.js'
    },
    { feature: 'clipboard', tier: TIER_CORE, card_li: ['0204'] },
    { feature: 'drag-drop', tier: TIER_CORE, card_li: ['0204'] },
    { feature: 'file-dialog', tier: TIER_CORE, card_li: ['0204'] },
    {
      feature: 'geolocation',
      tier: TIER_B,
      card_li: ['0605'],
      module: 'patch/rule/blinkMisc.js'
    },
    {
      feature: 'notification',
      tier: TIER_B,
      card_li: ['0605'],
      module: 'patch/rule/blinkMisc.js'
    },
    {
      feature: 'webauthn',
      tier: TIER_B,
      card_li: ['0607'],
      module: 'patch/rule/blinkIdentity.js'
    },
    {
      feature: 'download',
      tier: TIER_B,
      card_li: ['0607'],
      module: 'patch/rule/blinkIdentity.js'
    },
    // Device Bound Session Credentials: the network side and the browser side
    // are two arguments of upstream that only make sense together.
    {
      feature: 'device-bound-session',
      tier: TIER_A,
      card_li: ['0607'],
      arg_li: [
        { name: 'enable_device_bound_sessions' },
        { name: 'enable_bound_session_credentials' }
      ]
    },
    // Every peripheral and sensor is a Blink module over a device service.
    {
      feature: 'gamepad',
      tier: TIER_B,
      card_li: ['0608'],
      module: 'patch/rule/blinkDevice.js'
    },
    {
      feature: 'bluetooth',
      tier: TIER_B,
      card_li: ['0608'],
      module: 'patch/rule/blinkDevice.js'
    },
    {
      feature: 'usb',
      tier: TIER_B,
      card_li: ['0608'],
      module: 'patch/rule/blinkDevice.js'
    },
    {
      feature: 'hid',
      tier: TIER_B,
      card_li: ['0608'],
      module: 'patch/rule/blinkDevice.js'
    },
    {
      feature: 'midi',
      tier: TIER_B,
      card_li: ['0608'],
      module: 'patch/rule/blinkDevice.js'
    },
    {
      feature: 'sensor',
      tier: TIER_B,
      card_li: ['0608'],
      module: 'patch/rule/blinkDevice.js'
    },
    // PressureObserver: a Blink module over the compute pressure service.
    {
      feature: 'compute-pressure',
      tier: TIER_A,
      card_li: ['0608'],
      arg_li: [{ name: 'enable_compute_pressure' }]
    },
    // Three backends of WebNN, `declare_args` all and the first two on for
    // the five platform targets upstream: on, the three flip together; off,
    // WebNN keeps its service, `services/webnn` is an unconditional
    // dependency of //content/browser. The service reaches xnnpack through
    // `build_tflite_with_xnnpack` and LiteRT by another path, neither reads
    // these three: the patch of 0606 takes the two runtimes out.
    {
      feature: 'webnn',
      tier: TIER_A,
      card_li: ['0405', '0606'],
      arg_li: [
        { name: 'webnn_use_tflite' },
        { name: 'webnn_use_litert' },
        { name: 'webnn_use_chrome_ml_api' }
      ]
    },
    // The argument of the on device model service, on for the desktops and
    // iOS upstream. It only carries the switches: content/utility links the
    // service whatever it says, and Blink platform links LiteRT for its
    // language detection. The patch of 0606 takes the two out.
    {
      feature: 'built-in-ai',
      tier: TIER_B,
      card_li: ['0405', '0606'],
      module: 'patch/rule/upstreamFlag.js',
      arg_li: [{ name: 'use_on_device_model_service' }]
    },
    // Three system services of Linux. The other targets never compile
    // them, so their upstream defaults hold there.
    {
      feature: 'dbus',
      tier: TIER_A,
      card_li: ['0802'],
      arg_li: [{ name: 'use_dbus', no_os_li: ['mac', 'win', 'android', 'ios'] }]
    },
    {
      feature: 'udev',
      tier: TIER_A,
      card_li: ['0802'],
      arg_li: [{ name: 'use_udev', no_os_li: ['mac', 'win', 'android', 'ios'] }]
    },
    // `ui/gtk/BUILD.gn` asserts `use_gio` and `use_gtk` defaults to true on
    // Linux: dropping GIO drops GTK with it.
    {
      feature: 'gio',
      tier: TIER_A,
      card_li: ['0802'],
      arg_li: [
        { name: 'use_gio', no_os_li: ['mac', 'win', 'android', 'ios'] },
        {
          name: 'use_gtk',
          off: false,
          no_os_li: ['mac', 'win', 'android', 'ios']
        }
      ]
    },
    // The embedder links the crash reporter, content itself never does.
    { feature: 'crash-reporter', tier: TIER_CORE, card_li: ['0609'] },
    // A flag of the host app that never reaches the engine binary.
    { feature: 'macos-private-api', tier: TIER_CORE, card_li: ['0204'] },
    { feature: 'preset-minimal', card_li: [], is_preset: true },
    { feature: 'preset-standard', card_li: [], is_preset: true },
    { feature: 'preset-full', card_li: [], is_preset: true }
  ],
  LINK_LI = [
    // Wasm needs TurboFan or the DrumBrake interpreter, two GN asserts fail
    // otherwise. Lite mode and the baseline tier both run without TurboFan.
    {
      feature: 'jit',
      neg: true,
      with: 'wasm',
      arg_li: [{ name: 'v8_enable_drumbrake', on: true }]
    },
    {
      feature: 'jit-baseline',
      with: 'wasm',
      arg_li: [{ name: 'v8_enable_drumbrake', on: true }]
    }
  ],
  // The named feature sets. A preset nests the one before it, the members
  // keep their table order. No preset lists `jit`: a feature cannot turn on
  // for one target only and iOS refuses the JIT, a build that wants it
  // appends it by hand, `preset-standard,jit`.
  PRESET_LI = [
    [
      'preset-minimal',
      ['img-png', 'img-jpeg', 'canvas2d', 'storage-local', 'net-http']
    ],
    [
      'preset-standard',
      [
        'preset-minimal',
        'img-webp',
        'img-gif',
        'svg',
        'wasm',
        'websocket',
        'web-worker',
        'storage-indexeddb',
        'storage-cookie',
        'storage-cache',
        'clipboard',
        'drag-drop',
        'file-dialog',
        'brotli',
        'zstd',
        'intl-icu',
        'webauthn',
        'download'
      ]
    ],
    [
      'preset-full',
      [
        'preset-standard',
        'img-avif',
        'img-jxl',
        'img-bmp',
        'img-ico',
        'webgl',
        'webgpu',
        'webrtc',
        'shared-worker',
        'service-worker',
        'storage-opfs',
        'web-audio',
        'media-audio',
        'media-video',
        'pdf',
        'printing',
        'accessibility',
        'devtools',
        'http3-quic',
        'media-capture',
        'media-recorder',
        'webcodecs',
        'mdns',
        'net-reporting',
        'kerberos',
        'webxr',
        'gamepad',
        'bluetooth',
        'usb',
        'hid',
        'midi',
        'sensor',
        'push',
        'background-sync',
        'prerender'
      ]
    ]
  ],
  // The implications between features, `[feature, dep_li]`: a feature that
  // turns on pulls every feature it lists in, transitively.
  IMPLY_LI = [
    ['http3-quic', ['net-http']],
    ['websocket', ['net-http']],
    ['brotli', ['net-http']],
    ['zstd', ['net-http']],
    ['mdns', ['net-http']],
    ['net-reporting', ['net-http']],
    ['kerberos', ['net-http']],
    ['webrtc', ['media-capture', 'media-audio', 'media-video']],
    ['media-video', ['media-audio']],
    ['media-capture', ['media-audio', 'media-video']],
    ['webcodecs', ['media-audio', 'media-video']],
    ['media-recorder', ['media-capture']],
    ['media-proprietary', ['media-audio', 'media-video']],
    ['img-ico', ['img-png', 'img-bmp']],
    ['shared-worker', ['web-worker']],
    ['service-worker', ['web-worker']],
    ['push', ['service-worker']],
    ['background-sync', ['service-worker']],
    ['jit-baseline', ['jit']]
  ],
  // What a feature pulls in: the members of its preset and the features an
  // implication name, one map for both.
  FEATURE_MAP = new Map([...PRESET_LI, ...IMPLY_LI]),
  // The features of a build that names none: every preset, and the JIT. The
  // same for the two entries that write `args.gn`, so that both agree on
  // what the default build is.
  DEFAULT_FEATURE = 'preset-full,jit',
  // The feature names of a feature table, its presets among them, and the
  // features iOS refuses in it.
  nameLi = (table_li) => table_li.map((entry) => entry.feature),
  presetNameLi = (table_li) =>
    table_li.filter((entry) => entry.is_preset).map((entry) => entry.feature),
  iosBanNameLi = (table_li) =>
    table_li.filter((entry) => entry.is_ios_ban).map((entry) => entry.feature)
