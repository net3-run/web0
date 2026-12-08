// The `args.gn` lines every feature set shares. `script/lib/gnArg.js` puts
// them together with the lines of the features.

// An official build rewrites `chrome_pgo_phase` and a Chromium build that is
// not official turns `dcheck_always_on` on, so both are written out.
export const BASE_LI = [
    ['is_official_build', true],
    ['is_component_build', false],
    ['symbol_level', 0],
    ['blink_symbol_level', 0],
    ['v8_symbol_level', 0],
    ['chrome_pgo_phase', 0],
    ['dcheck_always_on', false],
    ['treat_warnings_as_errors', false]
  ],
  // Switched off in every feature set. Media remoting casts to a receiver
  // the embedding layer does not have, the validating command decoder is a
  // debug aid that only Android turns on upstream. Every entry was measured
  // by what turning it back on adds to the build: SwiftShader of Dawn 514
  // objects, the Vulkan backend of ANGLE 161, media remoting 104, IAMF 84,
  // the GL backend of ANGLE 44, the HLSL and GLSL writers of Tint 32 and 20.
  //
  // Not in the list on purpose: `gn gen` loads every target of the root
  // BUILD.gn, and on the desktop platforms they include the Chrome targets
  // that assert or depend on the flags below. `patch/buildMount.js` takes
  // those targets out of an embedding build; until it is applied they stay
  // at the upstream default.
  //   enable_extensions, enable_supervised_users
  //       assert() in chrome/common and chrome/test.
  //   enable_pdf, enable_printing
  //       assert() in chrome/browser/pdf and in the print preview, which
  //       needs the PDF viewer.
  //   safe_browsing_mode = 0
  //       the download and feedback targets need the Safe Browsing parts
  //       that only exist at 1 and 2.
  //   enable_swiftshader = false
  //       `chrome:swiftshader_binaries` and `content_shell_swiftshader_binaries`
  //       need `//ui/gl:swiftshader_vk_library_copy`, defined only while it
  //       is on.
  //
  // Not in the list for another reason: a flag can pass `gn gen` and fail the
  // build. `chrome_wide_echo_cancellation_supported = false` takes
  // `SYSTEM_LOOPBACK_AS_AEC_REFERENCE` with it, and `media/audio/mac/
  // audio_manager_mac.cc` reads `kSystemLoopbackAsAecReference` without the
  // guard of that flag, see 0401.
  //
  // An entry is [name, value], or the same with the `target_os` values it is
  // written for in third place.
  PURGE_LI = [
    ['enable_media_remoting', false],
    ['enable_validating_command_decoder', false],
    // Memory diagnostics that report through a crash handler, and the debug
    // page of the memory coordinator.
    ['enable_gwp_asan', false],
    ['cppgc_enable_object_names', false],
    ['enable_memory_coordinator_internals', false],
    // Ends at the Chrome layer.
    ['enable_paint_preview', false],
    // HarfBuzz shapes the text, the Rust port is an experiment upstream.
    ['enable_harfrust_gfx', false],
    // Immersive audio in MP4, behind a flag of upstream that is off.
    ['media_use_iamf_tools', false],
    // macOS draws through Metal in ANGLE and in Dawn, the other backends are
    // dead code there. Tint writes the shaders of Dawn for one backend each
    // and Metal reads MSL alone. The CGL and the SwiftShader switch of ANGLE
    // change nothing once GL and Vulkan are off, they are left to upstream.
    // The other platforms take theirs in their own cards.
    ['angle_enable_gl', false, ['mac']],
    ['angle_enable_vulkan', false, ['mac']],
    ['angle_build_vulkan_system_info', false, ['mac']],
    ['dawn_use_swiftshader', false, ['mac']],
    ['tint_build_glsl_writer', false, ['mac']],
    ['tint_build_hlsl_writer', false, ['mac']]
  ]
