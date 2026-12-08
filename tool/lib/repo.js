import { resolve } from 'node:path'

// Repository root, the issue tree and the crate tree. Paths in cards start
// with `./` or `../git/` and resolve from ROOT; the Chromium source the cards
// cite is `./engine/src/`, the source tree of the release tag.
export const ROOT = resolve(import.meta.dirname, '../..'),
  ISSUE_DIR = resolve(ROOT, 'issue'),
  CARGO_DIR = resolve(ROOT, 'crate')
