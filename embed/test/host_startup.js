// The startup script of the hosts of the engine (1401): the plugin is one
// the host brought, a library the engine loaded for the library form, a
// static entry for the archive form. The script imports it as `web0:demo`
// and answers with the exit of the application: 0 where the call went
// through the boundary, 1 where it did not.

import { loadPlugin, exit } from 'web0:app'

// `loadPlugin` names the plugin and finds it in the table the host filled
// before the first window; no library loads for it again (1401).
await loadPlugin(['demo'])

const { add } = await import('web0:demo')
exit(add(2, 3) === 5 ? 0 : 1)
