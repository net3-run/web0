// The root build file names every target of the tree, and the Chrome targets
// among them assert the flags that an embedding build turns off (0401). A
// `root_extra_deps` in args.gn marks the embedding build: the root groups
// that reach Chrome step aside, and one group names what is generated. With
// the default empty list upstream builds as before.

import { OP_INSERT_BEFORE, OP_REPLACE } from './lib/ruleApply.js'

const OFF = 'root_extra_deps == []',
  // A root group behind the condition `cond` leaves the embedding build out
  // of it. `next` is the first line of its body: it tells the groups that
  // share a condition apart.
  aside = (id, cond, next, indent = '') => ({
    id,
    file: 'BUILD.gn',
    op: OP_REPLACE,
    anchor: indent + 'if (' + cond + ') {\n' + next,
    with: indent + 'if (' + cond + ' && ' + OFF + ') {\n' + next
  })

export const rule_li = [
  {
    id: 'root_gn_all',
    file: 'BUILD.gn',
    op: OP_REPLACE,
    anchor: '  } else {\n    deps = [\n      "//base:base_perftests",',
    with:
      '  } else if (' +
      OFF +
      ') {\n    deps = [\n      "//base:base_perftests",'
  },
  aside('root_views_examples', 'toolkit_views', '  group("views_examples") {'),
  // The condition of this group ends on its second line.
  {
    id: 'root_auditor_desktop',
    file: 'BUILD.gn',
    op: OP_REPLACE,
    anchor: '((is_chromeos || is_win) && !use_ozone))) {',
    with: '((is_chromeos || is_win) && !use_ozone) && ' + OFF + ')) {'
  },
  aside(
    'root_auditor_chromeos',
    'is_chromeos',
    '  group("traffic_annotation_auditor_dependencies") {'
  ),
  aside(
    'root_auditor_android',
    'is_android && !is_cronet_build',
    '  # On CQ, run the Traffic Annotation Auditor'
  ),
  aside(
    'root_auditor_mac',
    'is_mac',
    '  # On CQ, run the Traffic Annotation Auditor'
  ),
  aside(
    'root_win_builders',
    'is_win',
    '  group("chrome_official_builder_no_unittests") {'
  ),
  aside(
    'root_chromeos_preflight',
    'is_chromeos',
    '  # This group is used to collect minimal targets'
  ),
  aside(
    'root_blink_tests',
    'use_blink && !is_cronet_build',
    '  group("chromedriver_group") {'
  ),
  aside(
    'root_builder_perf',
    '!is_ios && !is_android && !is_castos && !is_cronet_build',
    '    data_deps = [\n      "//components/tracing:tracing_perftests",',
    '  '
  ),
  aside(
    'root_fuzzing',
    '!is_ios && !is_android && !is_castos && !is_cronet_build',
    '  group("blackbox_fuzzing_targets") {'
  ),
  aside(
    'root_android_gen',
    'is_android && !is_cronet_build',
    '  group("optimize_gn_gen") {'
  ),
  aside(
    'root_webui_closure',
    'is_chromeos && enable_js_type_check',
    '  group("webui_closure_compile") {'
  ),
  {
    id: 'root_embed',
    file: 'BUILD.gn',
    op: OP_INSERT_BEFORE,
    anchor: 'group("all_rust") {',
    with: [
      'if (root_extra_deps != []) {',
      '  group("blink_webview_root") {',
      '    deps = root_extra_deps',
      '  }',
      '}',
      '',
      ''
    ].join('\n')
  }
]
