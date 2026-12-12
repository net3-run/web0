import { existsSync } from 'node:fs'
import { join } from 'node:path'

// DEPS brings depot_tools into the source tree: from the first sync on, the
// tree carries the tools of the release, pinned with it. The path is relative
// to `engine/`.
export const DEPOT_TOOLS = join('src', 'third_party', 'depot_tools'),
  // The tool of the source tree once DEPS brought it, before that the one on
  // PATH. Returns '' when there is neither. `Bun.which` reads PATH at launch
  // only, so a test that moves PATH at run time checks this in a child.
  depotFind = (engine_dir, name) => {
    const own = join(engine_dir, DEPOT_TOOLS, name)
    return existsSync(own) ? own : (Bun.which(name) ?? '')
  }
