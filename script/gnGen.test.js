import { chmod, mkdir, writeFile } from 'node:fs/promises'
import { join } from 'node:path'
import { expect, test } from 'bun:test'
import read from '@1-/read'
import { argParse } from '../lib/arg.js'
import reach from '../lib/graph.js'
import { scriptRun, testOf } from '../lib/test.js'
import { tripleLi } from '../lib/host.js'
import { ROOT } from '../lib/path.js'
import {
  FEATURE_LI,
  FEATURE_MAP,
  IMPLY_LI,
  LINK_LI,
  PRESET_LI,
  TIER_B,
  TIER_C
} from './lib/featureTable.js'
import { BASE_LI, PURGE_LI } from './lib/baseGn.js'
import { argsLi, buildKey, flagGniText, gniText } from './lib/gnArg.js'

const tmpMake = testOf('/tmp/web0-gn-'),
  VER = '161.0.8207.0',
  MAC = 'aarch64-apple-darwin',
  KEY = '161.0.8207.0-aarch64-apple-darwin-091198ef58ba',
  // The regression vectors of the build key.
  VECTOR_LI = JSON.parse(
    await read(join(import.meta.dirname, 'build_key_vector.json'))
  ),
  path_backup = process.env.PATH,
  activeOf = (name_li) => reach(name_li, FEATURE_MAP),
  // The lines of `args.gn` after the baseline.
  linesOf = (name_li, triple = MAC, target_env = 'device') => {
    const [head_li, ...rest_li] = argsLi(
      tripleLi(triple),
      activeOf(name_li),
      FEATURE_LI,
      LINK_LI,
      target_env
    )
    return rest_li
  },
  // `gnGen.js` on the command line, with the Chromium tag of the vectors.
  run = (...arg_li) => scriptRun('script/gnGen.js', '--ver', VER, ...arg_li),
  // The same without the compiler cache of the host.
  cli = (...arg_li) => run('--no-cc-wrapper', ...arg_li),
  hasLine = (line_li, line) => line_li.includes(line)

test('build_key equals the pinned vectors', () => {
  for (const {
    chromium_ver,
    target_triple,
    feature_li,
    build_key
  } of VECTOR_LI)
    expect(buildKey(chromium_ver, target_triple, feature_li)).toBe(build_key)
  // The first two vectors differ in order and duplicates only.
  expect(
    new Set(VECTOR_LI.slice(0, 2).map((item) => item.build_key)).size
  ).toBe(1)
})

test('the build key has no link mode segment', () => {
  const key = buildKey(VER, MAC, ['preset-minimal', 'jit'])
  expect(key).toBe(VER + '-' + MAC + '-' + key.split('-').at(-1))
  expect(key.split('-').at(-1)).toMatch(/^[0-9a-f]{12}$/)
  expect(key.includes('static') || key.includes('dynamic')).toBe(false)
})

test('the build key skips every preset of the table', () => {
  for (const [preset] of PRESET_LI)
    expect(buildKey(VER, MAC, ['jit', preset])).toBe(
      buildKey(VER, MAC, ['jit'])
    )
})

test('a preset and an implication expand from the table', () => {
  const active = activeOf(['preset-standard', 'http3-quic'])
  expect([...active].sort()).toEqual(
    [
      'brotli',
      'canvas2d',
      'clipboard',
      'download',
      'drag-drop',
      'file-dialog',
      'http3-quic',
      'img-gif',
      'img-jpeg',
      'img-png',
      'img-webp',
      'intl-icu',
      'net-http',
      'preset-minimal',
      'preset-standard',
      'storage-cache',
      'storage-cookie',
      'storage-indexeddb',
      'storage-local',
      'svg',
      'wasm',
      'web-worker',
      'webauthn',
      'websocket',
      'zstd'
    ].sort()
  )
  // A preset never pulls the JIT, iOS would refuse it.
  expect(active.has('jit')).toBe(false)
  expect(activeOf(['webrtc']).has('media-capture')).toBe(true)
  expect(activeOf(['img-ico']).has('img-bmp')).toBe(true)
  expect(activeOf(['jit-baseline']).has('jit')).toBe(true)
})

test('the preset expansion and the implication closure follow the table', () => {
  const preset_map = new Map(PRESET_LI),
    imply_map = new Map(IMPLY_LI),
    // An independent walk over the two lists: a member and an implication
    // pull in what they name, nothing else.
    grow = (seed_li) => {
      const out_set = new Set(seed_li)
      for (;;) {
        const next_li = [...out_set].flatMap((name) => [
          ...(preset_map.get(name) ?? []),
          ...(imply_map.get(name) ?? [])
        ])
        if (next_li.every((name) => out_set.has(name))) return out_set
        next_li.forEach((name) => out_set.add(name))
      }
    }
  // Every preset expands into exactly what its members pull in.
  for (const [preset, member_li] of PRESET_LI) {
    const want = grow(member_li)
    want.add(preset)
    expect([...activeOf([preset])].sort()).toEqual([...want].sort())
    expect(activeOf([preset]).has('jit')).toBe(false)
  }
  // Every implication closes over the same walk.
  for (const [feature, dep_li] of IMPLY_LI) {
    const want = grow(dep_li)
    want.add(feature)
    expect([...activeOf([feature])].sort()).toEqual([...want].sort())
  }
})

test('a Rust target triple maps to the GN target', () => {
  expect([
    tripleLi('aarch64-apple-darwin'),
    tripleLi('x86_64-apple-darwin'),
    tripleLi('x86_64-unknown-linux-gnu'),
    tripleLi('aarch64-unknown-linux-gnu'),
    tripleLi('x86_64-pc-windows-msvc'),
    tripleLi('aarch64-pc-windows-msvc'),
    tripleLi('aarch64-linux-android'),
    tripleLi('x86_64-linux-android'),
    tripleLi('aarch64-apple-ios'),
    tripleLi('aarch64-apple-ios-sim'),
    tripleLi('x86_64-apple-ios')
  ]).toEqual([
    ['mac', 'arm64'],
    ['mac', 'x64'],
    ['linux', 'x64'],
    ['linux', 'arm64'],
    ['win', 'x64'],
    ['win', 'arm64'],
    ['android', 'arm64'],
    ['android', 'x64'],
    ['ios', 'arm64'],
    ['ios', 'arm64'],
    ['ios', 'x64']
  ])
  expect([tripleLi('mips-elf'), tripleLi('armv7-linux-androideabi')]).toEqual([
    null,
    null
  ])
})

test('args.gn carries the baseline, the target and every feature argument', () => {
  const [head_li, ...rest_li] = argsLi(
    tripleLi(MAC),
    activeOf(['preset-minimal', 'svg', 'wasm'])
  )
  expect(head_li).toEqual([
    '# Baseline shared by every feature set.',
    'is_official_build = true',
    'is_component_build = false',
    'symbol_level = 0',
    'blink_symbol_level = 0',
    'v8_symbol_level = 0',
    'chrome_pgo_phase = 0',
    'dcheck_always_on = false',
    'treat_warnings_as_errors = false'
  ])
  expect(rest_li.slice(0, 4)).toEqual([
    '# Target.',
    'target_os = "mac"',
    'target_cpu = "arm64"',
    '# Upstream arguments switched by the active features.'
  ])
  // In the order of the table: code generation, then V8.
  expect(rest_li.slice(4, 8)).toEqual([
    'optimize_for_size = false',
    'v8_advanced_bigint_algorithms = true',
    'v8_enable_i18n_support = false',
    'v8_enable_temporal_support = false'
  ])
  expect(hasLine(rest_li, 'v8_enable_lite_mode = true')).toBe(true)
  expect(hasLine(rest_li, 'v8_enable_webassembly = true')).toBe(true)
  // The purge, one build argument per feature, then the mount.
  const purge_at = rest_li.indexOf(
      '# Off in every feature set, see script/lib/baseGn.js.'
    ),
    gni_at = rest_li.indexOf(
      '# The build arguments of web0, see embed/web0.gni.'
    )
  expect(gni_at - purge_at).toBe(1 + PURGE_LI.length)
  expect(rest_li.slice(-2)).toEqual([
    '# The embedding layer joins `gn_all` of the root build file.',
    'root_extra_deps = [ "//web0:web0" ]'
  ])
  // Exactly one build argument per feature, none for a preset.
  const gni_li = rest_li.filter((line) => line.startsWith('web0_'))
  expect(
    gni_li.map((line) =>
      line.split(' ')[0].slice('web0_'.length).replaceAll('_', '-')
    )
  ).toEqual(
    FEATURE_LI.filter((entry) => !entry.is_preset).map((entry) => entry.feature)
  )
  // In the order of the table.
  expect(
    gni_li
      .filter((line) => line.endsWith(' true'))
      .map((line) => line.split(' ')[0])
  ).toEqual([
    'web0_wasm',
    'web0_net_http',
    'web0_img_png',
    'web0_img_jpeg',
    'web0_svg',
    'web0_canvas2d',
    'web0_storage_local'
  ])
})

test('the iOS target writes use_blink and the environment of the build', async () => {
  const default_li = linesOf(['preset-minimal'], 'aarch64-apple-ios'),
    sim_li = linesOf(['preset-minimal'], 'aarch64-apple-ios', 'simulator')
  expect(default_li.slice(0, 5)).toEqual([
    '# Target.',
    'target_os = "ios"',
    'target_cpu = "arm64"',
    'target_environment = "device"',
    'use_blink = true'
  ])
  expect(hasLine(sim_li, 'target_environment = "simulator"')).toBe(true)
  // The other platforms name neither: `use_blink` is on upstream, the
  // environment exists only where GN asserts it.
  const mac_li = linesOf(['preset-minimal'])
  expect(mac_li.slice(0, 3)).toEqual([
    '# Target.',
    'target_os = "mac"',
    'target_cpu = "arm64"'
  ])
  expect(
    mac_li.some(
      (line) =>
        line.startsWith('target_environment') || line.startsWith('use_blink')
    )
  ).toBe(false)
  // The option of the command line reaches `args.gn`.
  const [code, out] = await cli(
    '--target',
    'aarch64-apple-ios',
    '--target-env',
    'simulator',
    '--features',
    'preset-minimal',
    '--dry-run'
  )
  expect([code, out.includes('target_environment = "simulator"')]).toEqual([
    0,
    true
  ])
})

test('the V8 tiers write one source argument and DrumBrake when TurboFan is gone', () => {
  const derived_li = ['v8_jitless', 'v8_enable_sparkplug', 'v8_enable_maglev']
  derived_li.forEach((line) => {
    expect(hasLine(linesOf(['preset-standard', 'wasm', 'jit']), line)).toBe(
      false
    )
    expect(
      hasLine(linesOf(['preset-minimal', 'wasm', 'jit-baseline']), line)
    ).toBe(false)
  })
  // The JIT tier on: TurboFan is there, Wasm needs no interpreter.
  const jit_li = linesOf(['preset-minimal', 'jit', 'wasm'])
  expect(hasLine(jit_li, 'v8_enable_lite_mode = false')).toBe(true)
  expect(hasLine(jit_li, 'v8_enable_drumbrake = true')).toBe(false)
  // Jitless: lite mode is the single switch, DrumBrake comes with Wasm.
  const lite_li = linesOf(['preset-minimal', 'wasm'])
  expect(hasLine(lite_li, 'v8_enable_lite_mode = true')).toBe(true)
  expect(hasLine(lite_li, 'v8_enable_drumbrake = true')).toBe(true)
  // The baseline tier keeps Sparkplug and drops TurboFan, Maglev follows.
  const base_li = linesOf(['preset-minimal', 'jit-baseline', 'wasm'])
  expect([
    hasLine(base_li, 'v8_enable_lite_mode = false'),
    hasLine(base_li, 'v8_enable_turbofan = false'),
    hasLine(base_li, 'v8_enable_drumbrake = true')
  ]).toEqual([true, true, true])
  // Without Wasm the baseline tier writes no interpreter.
  expect(
    hasLine(
      linesOf(['preset-minimal', 'jit-baseline']),
      'v8_enable_drumbrake = true'
    )
  ).toBe(false)
})

test('an argument follows its shape in the table', async () => {
  const feature_li = [
      { feature: 'plain' },
      { feature: 'inverted', arg_li: [{ name: 'up_inverted', neg: true }] },
      // A value only while on, the upstream default otherwise.
      { feature: 'branded', arg_li: [{ name: 'up_branding', on: 'Chrome' }] },
      { feature: 'preset', is_preset: true },
      {
        feature: 'switched',
        arg_li: [{ name: 'up_switched', on: false, off: true }]
      },
      // A value only while off.
      { feature: 'phone', arg_li: [{ name: 'up_phone', off: false }] },
      // Nothing on iOS: the upstream default of the platform holds there.
      {
        feature: 'desktop',
        arg_li: [{ name: 'up_desktop', no_os_li: ['ios'] }]
      }
    ],
    purgeHead = '# Off in every feature set, see script/lib/baseGn.js.',
    // What a platform gets of the purge.
    purgeOf = (line_li) =>
      line_li.slice(
        line_li.indexOf(purgeHead) + 1,
        line_li.indexOf('# The build arguments of web0, see embed/web0.gni.')
      ),
    mount_li = [
      '# The embedding layer joins `gn_all` of the root build file.',
      'root_extra_deps = [ "//web0:web0" ]'
    ],
    run = (name_li, triple = MAC) => {
      const [head_li, ...rest_li] = argsLi(
        tripleLi(triple),
        reach(name_li, new Map()),
        feature_li,
        []
      )
      return rest_li
    }
  expect(run(['plain', 'branded'])).toEqual([
    '# Target.',
    'target_os = "mac"',
    'target_cpu = "arm64"',
    '# Upstream arguments switched by the active features.',
    'up_inverted = true',
    'up_branding = "Chrome"',
    'up_switched = true',
    'up_phone = false',
    'up_desktop = false',
    purgeHead,
    // Every entry is written for macOS, the scoped ones name it.
    ...PURGE_LI.map(([name, value]) => name + ' = ' + value),
    '# The build arguments of web0, see embed/web0.gni.',
    'web0_plain = true',
    'web0_inverted = false',
    'web0_branded = true',
    'web0_switched = false',
    'web0_phone = false',
    'web0_desktop = false',
    ...mount_li
  ])
  // On, `phone` keeps the upstream default; `desktop` is off.
  expect(run(['inverted', 'switched', 'phone']).slice(4, 9)).toEqual([
    'up_inverted = false',
    'up_switched = false',
    'up_desktop = false',
    purgeHead,
    ...PURGE_LI.slice(0, 1).map(([name, value]) => name + ' = ' + value)
  ])
  // `phone` writes nothing while on, `desktop` nothing for iOS.
  expect(hasLine(run(['phone']), 'up_phone = true')).toBe(false)
  expect(hasLine(run(['desktop'], 'aarch64-apple-ios'), 'up_desktop')).toBe(
    false
  )
  // The backends of ANGLE, of Dawn and of Tint are macOS only, Linux keeps
  // its defaults.
  const scoped_li = PURGE_LI.filter(([, , os_li]) => os_li)
  expect(scoped_li.length).toBe(6)
  scoped_li.forEach(([name]) =>
    expect(hasLine(run(['plain'], 'x86_64-unknown-linux-gnu'), name)).toBe(
      false
    )
  )
  // A link rule leaves an argument out on a platform it names.
  const link_li = argsLi(
    tripleLi(MAC),
    new Set(['plain', 'preset', 'wasm']),
    feature_li,
    [
      {
        feature: 'plain',
        with: 'wasm',
        arg_li: [
          { name: 'up_link' },
          { name: 'up_link_mac', no_os_li: ['mac'] }
        ]
      }
    ]
  )
  expect([
    hasLine(link_li, 'up_link = true'),
    hasLine(link_li, 'up_link_mac = true')
  ]).toEqual([true, false])
  // The flags of the generated header: one string per build argument.
  expect(flagGniText(feature_li)).toBe(
    [
      ...(await read(join(ROOT, 'embed/web0_flag.gni')))
        .split('\n')
        .slice(0, 6),
      '  "WEB0_PLAIN=$web0_plain",',
      '  "WEB0_INVERTED=$web0_inverted",',
      '  "WEB0_BRANDED=$web0_branded",',
      '  "WEB0_SWITCHED=$web0_switched",',
      '  "WEB0_PHONE=$web0_phone",',
      '  "WEB0_DESKTOP=$web0_desktop",',
      ']',
      ''
    ].join('\n')
  )
})

test('a patch tier names the module that carries its switch', () => {
  expect(
    FEATURE_LI.filter(
      (entry) => entry.tier === TIER_B || entry.tier === TIER_C
    ).every((entry) => entry.module)
  ).toBe(true)
  expect(LINK_LI.length).toBeGreaterThan(0)
})

test('args.gn snapshots of the five platforms', () => {
  const snap = (triple) =>
    JSON.stringify(argsLi(tripleLi(triple), activeOf(['preset-standard'])))
  for (const triple of [
    'aarch64-apple-darwin',
    'x86_64-unknown-linux-gnu',
    'x86_64-pc-windows-msvc',
    'aarch64-linux-android',
    'aarch64-apple-ios'
  ])
    expect(snap(triple)).toMatchSnapshot(triple)
  // The optional capabilities of 0402 and 0405 are members of the full
  // preset; the snapshot pins the values their names turn on.
  expect(
    JSON.stringify(argsLi(tripleLi(MAC), activeOf(['preset-full'])))
  ).toMatchSnapshot('preset-full on macOS')
})

test('the two gni of embed/ are what the table generates', async () => {
  const text = await read(join(ROOT, 'embed/web0.gni')),
    entry_li = FEATURE_LI.filter((entry) => !entry.is_preset),
    body_li = text.split('\n').slice(4, -2)
  expect(text).toBe(gniText())
  expect(body_li.length).toBe(entry_li.length)
  expect(
    body_li.every((line) => /^  web0_[a-z0-9_]+ = false$/.test(line))
  ).toBe(true)
  // One `NAME=value` string per build argument, in the same order.
  const flag_text = await read(join(ROOT, 'embed/web0_flag.gni'))
  expect(flag_text).toBe(flagGniText())
  expect(flag_text.split('\n').slice(6, -2)).toEqual(
    body_li.map((line) => {
      const name = line.trim().split(' ')[0]
      return '  "' + name.toUpperCase() + '=$' + name + '",'
    })
  )
  // The command line writes the three and names them.
  expect(await cli('--gen')).toEqual([
    0,
    'gen: embed/web0.gni, embed/web0_flag.gni, crate/tool/cfg/src/table.rs\n'
  ])
})

test('the switches of the table write what their cards verified', () => {
  // The codecs and the branding of FFmpeg go together.
  const codec_li = linesOf(['preset-minimal', 'media-proprietary'])
  expect(
    ['proprietary_codecs = true', 'ffmpeg_branding = "Chrome"'].map((line) =>
      hasLine(codec_li, line)
    )
  ).toEqual([true, true])
  // Off, the branding stays at its upstream default.
  const plain_li = linesOf(['preset-minimal'])
  expect(hasLine(plain_li, 'proprietary_codecs = false')).toBe(true)
  expect(plain_li.some((line) => line.startsWith('ffmpeg_branding'))).toBe(
    false
  )
  // The two image decoders are on upstream; off, both go false.
  const avif_li = linesOf(['preset-minimal', 'img-avif']),
    jxl_li = linesOf(['preset-minimal', 'img-jxl'])
  expect([
    hasLine(plain_li, 'enable_dav1d_decoder = false'),
    hasLine(plain_li, 'enable_jxl_decoder = false'),
    hasLine(avif_li, 'enable_dav1d_decoder = true'),
    hasLine(jxl_li, 'enable_jxl_decoder = true'),
    // AV1 derives from the dav1d switch, it is never written.
    avif_li.some((line) => line.startsWith('enable_av1_decoder'))
  ]).toEqual([true, true, true, true, false])
  // The software decoders: FFmpeg for audio and demuxing, libvpx for video.
  const video_li = linesOf(['preset-minimal', 'media-video'])
  expect([
    hasLine(plain_li, 'media_use_ffmpeg = false'),
    hasLine(plain_li, 'media_use_libvpx = false'),
    hasLine(plain_li, 'enable_ffmpeg_video_decoders = false'),
    hasLine(video_li, 'media_use_libvpx = true'),
    // On, the video decoders of FFmpeg stay with the platform default.
    video_li.some((line) => line.startsWith('enable_ffmpeg_video_decoders'))
  ]).toEqual([true, true, true, true, false])
  // The content filters are named after what is left out.
  expect(
    hasLine(
      linesOf(['preset-minimal', 'brotli']),
      'disable_brotli_filter = false'
    )
  ).toBe(true)
  // The optional capabilities of 0405 switch on with their features.
  const optional_li = linesOf([
    'preset-standard',
    'mdns',
    'net-reporting',
    'kerberos',
    'webxr'
  ])
  expect(
    ['enable_mdns', 'enable_reporting', 'use_kerberos', 'enable_vr'].map(
      (name) => hasLine(optional_li, name + ' = true')
    )
  ).toEqual([true, true, true, true])
  // Off, all four stay false; iOS compiles neither Kerberos nor VR.
  expect(
    ['enable_mdns', 'enable_reporting', 'use_kerberos', 'enable_vr'].map(
      (name) => hasLine(plain_li, name + ' = false')
    )
  ).toEqual([true, true, true, true])
  expect(
    ['use_kerberos', 'enable_vr'].map((name) =>
      hasLine(
        linesOf(['preset-minimal', 'kerberos', 'webxr'], 'aarch64-apple-ios'),
        name
      )
    )
  ).toEqual([false, false])
  // The on device model switch follows built-in-ai.
  expect([
    hasLine(plain_li, 'use_on_device_model_service = false'),
    hasLine(
      linesOf(['preset-minimal', 'built-in-ai']),
      'use_on_device_model_service = true'
    )
  ]).toEqual([true, true])
  // Three backends of WebNN turn together.
  const webnn_li = linesOf(['preset-minimal', 'webnn'])
  ;['webnn_use_tflite', 'webnn_use_litert', 'webnn_use_chrome_ml_api'].forEach(
    (name) => {
      expect(hasLine(plain_li, name + ' = false')).toBe(true)
      expect(hasLine(webnn_li, name + ' = true')).toBe(true)
    }
  )
  // The audio decoders of FFmpeg and of Symphonia go together, and the AV1
  // encoder leaves with video. On, libaom keeps the upstream default.
  expect([
    hasLine(plain_li, 'media_use_symphonia = false'),
    hasLine(plain_li, 'enable_libaom = false'),
    video_li.some((line) => line.startsWith('enable_libaom'))
  ]).toEqual([true, true, false])
  // Code generation for size: upstream takes -O2 and the BigInt algorithms.
  const size_li = linesOf(['preset-minimal', 'opt-size'])
  expect([
    hasLine(size_li, 'optimize_for_size = true'),
    hasLine(size_li, 'v8_advanced_bigint_algorithms = false'),
    hasLine(plain_li, 'optimize_for_size = false'),
    hasLine(plain_li, 'v8_advanced_bigint_algorithms = true')
  ]).toEqual([true, true, true, true])
  // The desktop build locks these three, none carries an argument.
  ;['pdf', 'printing', 'software-gpu'].forEach((feature) =>
    expect(FEATURE_LI.find((entry) => entry.feature === feature).arg_li).toBe(
      undefined
    )
  )
})

test('the Linux system services follow their features', () => {
  const linux = 'aarch64-unknown-linux-gnu',
    name_li = ['use_dbus', 'use_udev', 'use_gio', 'use_gtk'],
    off_li = linesOf(['preset-minimal'], linux)
  expect(name_li.map((name) => hasLine(off_li, name + ' = false'))).toEqual([
    true,
    true,
    true,
    true
  ])
  // On, GIO leaves `use_gtk` at the upstream default, true on Linux.
  const on_li = linesOf(['preset-minimal', 'dbus', 'udev', 'gio'], linux)
  expect([
    hasLine(on_li, 'use_dbus = true'),
    hasLine(on_li, 'use_udev = true'),
    hasLine(on_li, 'use_gio = true'),
    on_li.some((line) => line.startsWith('use_gtk'))
  ]).toEqual([true, true, true, false])
  // Only Linux declares them, no other target writes an argument.
  const mac_li = linesOf(['preset-minimal', 'dbus', 'udev', 'gio'])
  expect(name_li.map((name) => hasLine(mac_li, name))).toEqual([
    false,
    false,
    false,
    false
  ])
})

test('every args.gn carries the baseline and the purge, never a removed switch', () => {
  const gone_li = [
      'enable_nacl',
      'use_crashpad',
      'enable_safe_browsing',
      'enable_service_discovery',
      'use_thin_lto'
    ],
    scoped_li = PURGE_LI.filter(([, , os_li]) => os_li)
  for (const triple of [
    'aarch64-apple-darwin',
    'x86_64-unknown-linux-gnu',
    'x86_64-pc-windows-msvc',
    'aarch64-linux-android',
    'aarch64-apple-ios'
  ])
    for (const name_li of [[], ['preset-full'], ['preset-minimal', 'jit']]) {
      const line_li = argsLi(tripleLi(triple), activeOf(name_li)).flat()
      expect(line_li.slice(1, 1 + BASE_LI.length)).toEqual(
        BASE_LI.map(([name, value]) => name + ' = ' + value)
      )
      PURGE_LI.forEach(([name, value, os_li]) =>
        expect(hasLine(line_li, name + ' = ' + value)).toBe(
          os_li ? os_li.includes(tripleLi(triple)[0]) : true
        )
      )
      gone_li.forEach((name) =>
        expect(line_li.some((line) => line.startsWith(name + ' '))).toBe(false)
      )
    }
  // macOS is the one platform the scoped entries are written for.
  expect(scoped_li.every(([, , os_li]) => os_li.join() === 'mac')).toBe(true)
})

test('iOS refuses the JIT before anything is written', async () => {
  for (const [name_li, feature] of [
    [['preset-minimal', 'jit'], 'jit'],
    // The baseline tier implies the JIT.
    [['preset-minimal', 'jit-baseline'], 'jit']
  ]) {
    const [code, out] = await cli(
      '--target',
      'aarch64-apple-ios',
      '--features',
      name_li.join(','),
      '--dry-run'
    )
    expect([code, out]).toEqual([4, '✗ [4] ' + feature + '\n'])
  }
  expect(
    (
      await cli(
        '--target',
        'aarch64-apple-ios-sim',
        '--features',
        'preset-minimal,wasm',
        '--dry-run'
      )
    )[0]
  ).toBe(0)
})

test('an option never takes another option as its value', () => {
  const spec = { '--tag': [1], '--init': [2, true] },
    parse = (...arg_li) => argParse(arg_li, spec)
  // The next option is not a value: `--tag` is left without one.
  expect(parse('--tag', '--init')).toEqual([[], [], '--tag needs a value'])
  // The `=` form carries the value beside the option.
  expect(parse('--tag=161.0.8207.0', '--init')).toEqual([
    [
      [1, '161.0.8207.0'],
      [2, true]
    ],
    [],
    ''
  ])
  // Nothing behind it is the same failure.
  expect(parse('--tag')).toEqual([[], [], '--tag needs a value'])
  // A negative number is a value.
  expect(parse('--tag', '-1')).toEqual([[[1, '-1']], [], ''])
  // A switch has no value to take.
  expect(parse('--init=1')).toEqual([[], [], '--init=1'])
})

test('the command line reports the build key and rejects what it does not know', async () => {
  const [code, out] = await cli(
    '--target',
    MAC,
    '--features',
    'preset-minimal',
    '--dry-run'
  )
  expect(code).toBe(0)
  expect(out.split('\n').slice(0, 4)).toEqual([
    'build key: ' + VECTOR_LI[0].build_key,
    '# Generated by script/gnGen.js, do not edit.',
    '# build key: ' + VECTOR_LI[0].build_key,
    '# Baseline shared by every feature set.'
  ])
  expect([
    await cli('--features', 'nope', '--dry-run'),
    await cli('--target', 'mips-elf', '--dry-run'),
    await cli('--link', 'shared', '--dry-run'),
    await cli('--bogus'),
    await cli('--target')
  ]).toEqual([
    [3, '✗ [3] nope\n'],
    [2, '✗ [2] mips-elf\n'],
    // The link mode is gone with the features it named.
    [1, expect.stringContaining('unknown option: --link')],
    [1, expect.stringContaining('unknown option: --bogus')],
    [1, expect.stringContaining('--target needs a value')]
  ])
  // Given twice, the last value of an option wins, as with `--target`.
  const [, again] = await cli('--cc-wrapper', 'sccache', '--dry-run')
  expect(again).toContain('cc_wrapper = "sccache"')
})

test('no feature given is the default build, here as in build.js', async () => {
  // The two entries that write `args.gn` name the same build as the default.
  expect(await cli('--dry-run')).toEqual(
    await cli('--dry-run', '--features', 'preset-full,jit')
  )
})

test('a run writes args.gn under its build key and names the compiler cache', async () => {
  const base = await tmpMake()
  // A gn of the host would fail on the empty source dir beside the output.
  await mkdir(join(base, 'bin'))
  process.env.PATH = join(base, 'bin')
  const out_dir = join(base, 'out'),
    [code, out] = await run(
      '--target',
      MAC,
      '--features',
      'preset-minimal,wasm',
      '--cc-wrapper',
      'sccache',
      '--out',
      out_dir,
      '--src',
      base
    )
  expect(code).toBe(0)
  const path = join(out_dir, KEY, 'args.gn')
  expect(out).toBe('build key: ' + KEY + '\nargs: ' + path + '\n')
  const text = await read(path)
  expect(text.split('\n').slice(11, 14)).toEqual([
    '# Compiler cache found on PATH.',
    'cc_wrapper = "sccache"',
    '# Target.'
  ])
})

test('a missing source root skips the gn check even with a gn on PATH', async () => {
  const base = await tmpMake()
  const bin_dir = join(base, 'bin')
  await mkdir(bin_dir)
  // The check would fail the run if it ever reached this gn.
  await writeFile(join(bin_dir, 'gn'), '#!/bin/sh\nexit 1\n')
  await chmod(join(bin_dir, 'gn'), 0o755)
  process.env.PATH = bin_dir + ':' + path_backup
  const [code] = await cli(
    '--target',
    MAC,
    '--features',
    'preset-minimal',
    '--out',
    join(base, 'out'),
    '--src',
    join(base, 'gone')
  )
  expect(code).toBe(0)
})

test('gn checks the arguments once it generated the directory', async () => {
  const base = await tmpMake()
  const bin_dir = join(base, 'bin'),
    src_dir = join(base, 'src'),
    out_dir = join(base, 'out')
  await mkdir(bin_dir)
  await mkdir(src_dir)
  // A stub of `gn gen <out>`, the one `gn` a generation runs: it fails on a
  // `fail` file beside it and prints the lines of it, and warns the way
  // `gn` warns about an argument no buildfile declares, one warning per
  // name of a `forget` file in the output directory, at the line of
  // `args.gn` the name sits on.
  const stub = join(bin_dir, 'gn')
  await writeFile(
    stub,
    [
      '#!/bin/sh',
      '# $1 is `gen`, $2 the output directory.',
      'echo "$1 $2" >> "' + join(base, 'called') + '"',
      'if [ -f "' + join(base, 'fail') + '" ]; then',
      '  cat "' + join(base, 'fail') + '" >&2',
      '  exit 1',
      'fi',
      'if [ -f "$2/forget" ]; then',
      '  while IFS= read -r name; do',
      '    # A name of `!N` warns at the line N of `args.gn`, beyond the names',
      '    # the file holds: a test reaches a warning at a line of its choosing.',
      '    case $name in',
      "      '!'*) n=${name#!} ;;",
      '      *)',
      '        n=$(grep -n "^$name = " "$2/args.gn")',
      '        n=${n%%:*}',
      '        ;;',
      '    esac',
      '    echo "WARNING at build arg file (use \\"gn args <out_dir>\\" to edit):$n:19: Build argument has no effect."',
      '    echo "The variable \\"$name\\" was set as a build argument"',
      '    echo "but never appeared in a declare_args() block in any buildfile."',
      '  done < "$2/forget"',
      'fi',
      'echo "Done. Made 1 target from 1 file in 0ms"',
      ''
    ].join('\n')
  )
  await chmod(stub, 0o755)
  process.env.PATH = bin_dir + ':' + path_backup
  const run = () =>
      cli(
        '--target',
        MAC,
        '--features',
        'preset-minimal',
        '--out',
        out_dir,
        '--src',
        src_dir
      ),
    key_dir = join(out_dir, VECTOR_LI[0].build_key)
  const [ok_code] = await run()
  expect(ok_code).toBe(0)
  // One `gn gen`, the whole verification: nothing else spawns `gn`.
  expect(await read(join(base, 'called'))).toBe('gen ' + key_dir + '\n')
  // An argument `gn` does not declare. `gn gen` names one undeclared
  // argument a generation, the report says so.
  await writeFile(join(key_dir, 'forget'), 'is_official_build\n')
  expect(await run()).toEqual([
    5,
    '✗ [5] is_official_build (gn names one undeclared argument a generation, fix it and run again for the next)\n'
  ])
  // Every warning of the output names an argument, the report joins them.
  await writeFile(join(key_dir, 'forget'), 'is_official_build\ntarget_os\n')
  expect(await run()).toEqual([
    5,
    '✗ [5] is_official_build, target_os (gn names one undeclared argument a generation, fix it and run again for the next)\n'
  ])
  // A warning whose line of `args.gn` is no argument line, here the header
  // comment: again the warning itself is what the report says.
  await writeFile(join(key_dir, 'forget'), '!1\n')
  expect(await run()).toEqual([
    5,
    expect.stringContaining(
      'WARNING at build arg file (use "gn args <out_dir>" to edit):1:19: Build argument has no effect.'
    )
  ])
  // A warning whose line is beyond `args.gn`: `gn` warned, so the run fails
  // and the warning itself is what the report says.
  await writeFile(join(key_dir, 'forget'), '!99999\n')
  expect(await run()).toEqual([
    5,
    expect.stringContaining(
      'WARNING at build arg file (use "gn args <out_dir>" to edit):99999:19: Build argument has no effect.'
    )
  ])
  // A `gn gen` that fails is reported in the words of `gn`.
  const fail = join(base, 'fail'),
    said = (text) => '✗ [5] ' + text + '\n'
  await writeFile(fail, 'ERROR at build arg file:1:1: made up\n')
  expect(await run()).toEqual([5, said('ERROR at build arg file:1:1: made up')])
  // What an error says, without the chain of the files `gn` included.
  await writeFile(
    fail,
    [
      'ERROR at //web0/BUILD.gn:154:7: Undefined identifier',
      '  if (enable_vr) {',
      '      ^--------',
      'See build arg file (use "gn args <out_dir>" to edit):141:21: which caused the file to be included.',
      'root_extra_deps = [ "//web0:web0" ]',
      '                    ^------------',
      ''
    ].join('\n')
  )
  expect(await run()).toEqual([
    5,
    said(
      'ERROR at //web0/BUILD.gn:154:7: Undefined identifier\n' +
        '  if (enable_vr) {\n' +
        '      ^--------'
    )
  ])
  // The traceback of a script that failed is long: the first lines and the
  // last ones stay.
  const trace_li = Array.from({ length: 30 }, (_, idx) => 'line ' + idx)
  await writeFile(fail, trace_li.join('\n') + '\n')
  expect(await run()).toEqual([
    5,
    said([...trace_li.slice(0, 5), '…', ...trace_li.slice(-5)].join('\n'))
  ])
  // An output that starts with the chain has no error in front of it:
  // nothing to cut, the line stays whole.
  await writeFile(
    fail,
    'See build arg file (use "gn args <out>" to edit):1:21:\n'
  )
  expect(await run()).toEqual([
    5,
    said('See build arg file (use "gn args <out>" to edit):1:21:')
  ])
  // An output of no line: the code of the failure is all there is.
  await writeFile(fail, '')
  expect(await run()).toEqual([5, said('')])
})
