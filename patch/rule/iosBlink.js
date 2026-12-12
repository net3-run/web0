// `//components:components_unittests` collects two bundle_data targets that
// name the same three files of the optimization guide test data on iOS:
// `components/optimization_guide/core/BUILD.gn` names them on every platform,
// and `components/test/data/optimization_guide/unit_tests_bundle_data.filelist`
// names them for iOS. `gn gen` refuses the two outputs of one path
// (`Duplicate output file`). The filelist is read by
// `bundle_data_from_filelist` alone, a template that asserts
// `current_os == "ios"`, so on iOS the core target becomes a group of the same
// name and the filelist stays the one provider of the files.

import { OP_REPLACE } from '../lib/ruleApply.js'

const FILE = 'components/optimization_guide/core/BUILD.gn',
  SOURCE_LI = [
    '//components/test/data/optimization_guide/bert_page_topics_model.tflite',
    '//components/test/data/optimization_guide/invalid_model.crx3',
    '//components/test/data/optimization_guide/simple_test.tflite'
  ],
  sourceLi = (indent) =>
    SOURCE_LI.map((source) => indent + '"' + source + '",')

export const rule_li = [
  {
    id: 'ios_optimization_guide_bundle',
    file: FILE,
    op: OP_REPLACE,
    anchor: [
      'bundle_data("unit_tests_bundle_data") {',
      '  visibility = [ ":unit_tests" ]',
      '  testonly = true',
      '  sources = [',
      ...sourceLi('    '),
      '  ]',
      '  outputs = [ "{{bundle_resources_dir}}/" +',
      '              "{{source_root_relative_dir}}/{{source_file_part}}" ]',
      '}'
    ].join('\n'),
    with: [
      'if (is_ios) {',
      '  # The iOS filelist of',
      '  # //components/test:optimization_guide_test_bundle_data names the files.',
      '  group("unit_tests_bundle_data") {',
      '    visibility = [ ":unit_tests" ]',
      '    testonly = true',
      '  }',
      '} else {',
      '  bundle_data("unit_tests_bundle_data") {',
      '    visibility = [ ":unit_tests" ]',
      '    testonly = true',
      '    sources = [',
      ...sourceLi('      '),
      '    ]',
      '    outputs = [ "{{bundle_resources_dir}}/" +',
      '                "{{source_root_relative_dir}}/{{source_file_part}}" ]',
      '  }',
      '}'
    ].join('\n')
  }
]
