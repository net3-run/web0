// The build graph of //content lets only //content depend on some of its
// targets. The client is an embedder outside of it: a header it includes
// the way `gn check` accepts is one it has to be allowed to depend on.

import { OP_REPLACE } from '../lib/ruleApply.js'

export const rule_li = [
  {
    // `content/public/common/content_switches.h` belongs to `:switches`, and
    // `common_sources` checks its includes strictly: the switch constants
    // are reached through their own target (0202).
    id: 'content_common_switches_visibility',
    file: 'content/public/common/BUILD.gn',
    op: OP_REPLACE,
    anchor: 'source_set("switches") {\n  visibility = [ "//content/*" ]',
    with: 'source_set("switches") {\n  visibility = [ "//content/*", "//web0/*" ]'
  }
]
