// The one moment V8 becomes usable in the process, for the client whose
// startup script waits for it (2001). Blink initializes V8 on the thread of
// the in-process renderer, and `gin::IsolateHolder` is what records it: the
// hook tells the waiting client from there, instead of the client looking
// every 5ms.

import { OP_INSERT_AFTER, OP_INSERT_BEFORE } from '../lib/ruleApply.js'

const HEADER = 'gin/public/isolate_holder.h',
  SOURCE = 'gin/isolate_holder.cc'

export const rule_li = [
  {
    // The callback is a `base::OnceClosure`: the client binds the hop to its
    // own thread into it, so gin knows no thread of the embedder.
    id: 'v8_init_hook_include',
    file: HEADER,
    op: OP_INSERT_BEFORE,
    anchor: '#include "base/memory/raw_ptr.h"\n',
    with: '#include "base/functional/callback.h"\n'
  },
  {
    // The slot lives to the end of the process on purpose: its callback may
    // never run, and a destructor at exit would have nothing to tell.
    id: 'v8_init_hook_source_include',
    file: SOURCE,
    op: OP_INSERT_BEFORE,
    anchor: '#include "base/system/sys_info.h"\n',
    with: '#include "base/no_destructor.h"\n'
  },
  {
    id: 'v8_init_hook_decl',
    file: HEADER,
    op: OP_INSERT_AFTER,
    anchor:
      '                         v8::OOMErrorCallback oom_error_callback = nullptr);\n',
    with: [
      '',
      '  // web0: tells the watcher once `Initialize` has set the process up, on',
      '  // the thread that called it (2001). Set before the renderer that',
      '  // initializes V8 starts.',
      '  static void SetInitializedCallback(base::OnceClosure callback);',
      ''
    ].join('\n')
  },
  {
    id: 'v8_init_hook_slot',
    file: SOURCE,
    op: OP_INSERT_AFTER,
    anchor: 'v8::OOMErrorCallback g_oom_error_callback = nullptr;\n',
    with: [
      '',
      '// web0: the one watcher of the process, run by the last line of',
      '// `Initialize` (2001).',
      'base::NoDestructor<base::OnceClosure> g_initialized_callback;',
      ''
    ].join('\n')
  },
  {
    // The last assignment of `Initialize`: `Initialized()` already answers
    // true here.
    id: 'v8_init_hook_run',
    file: SOURCE,
    op: OP_INSERT_AFTER,
    anchor: '  g_oom_error_callback = oom_error_callback;\n',
    with: [
      '  if (!g_initialized_callback->is_null()) {',
      '    std::move(*g_initialized_callback).Run();',
      '  }',
      ''
    ].join('\n')
  },
  {
    id: 'v8_init_hook_set',
    file: SOURCE,
    op: OP_INSERT_BEFORE,
    anchor: '// static\nbool IsolateHolder::Initialized() {\n',
    with: [
      '// static',
      'void IsolateHolder::SetInitializedCallback(base::OnceClosure callback) {',
      '  *g_initialized_callback = std::move(callback);',
      '}',
      '',
      ''
    ].join('\n')
  }
]
