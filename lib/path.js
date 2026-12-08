import { resolve } from 'node:path'
import read from '@1-/read'

// The repository and what it holds. A script resolves its paths from here,
// the tests too.

export const ROOT = resolve(import.meta.dirname, '..'),
  ENGINE_DIR = resolve(ROOT, 'engine'),
  // The source tree of the release tag, `chromium.ver` names it.
  SRC_DIR = resolve(ENGINE_DIR, 'src'),
  VER_PATH = resolve(ENGINE_DIR, 'chromium.ver'),
  // One build directory per build key.
  OUT_DIR = resolve(ENGINE_DIR, 'out'),
  // What `patch.js` remembers of the tree it patched.
  STATE_PATH = resolve(ENGINE_DIR, 'patch_state.json'),
  ISSUE_DIR = resolve(ROOT, 'issue'),
  EMBED_DIR = resolve(ROOT, 'embed'),
  // The templates the add rules of `patch.js` copy into the tree.
  TEMPLATE_DIR = resolve(EMBED_DIR, 'patch'),
  // The Chromium release tag the tree is pinned to.
  verRead = async () => (await read(VER_PATH)).trim()
