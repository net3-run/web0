#!/usr/bin/env -S bun
import { argTake, errExit } from '../lib/arg.js'
import { ENGINE_DIR } from '../lib/path.js'
import {
  ERR_IO,
  OPT_INIT,
  OPT_IS_DRY,
  OPT_IS_HOOK,
  OPT_OS,
  OPT_REMOTE,
  OPT_SYNC,
  OPT_TAG,
  syncRun
} from './lib/syncRun.js'

const USAGE =
    'usage: ./script/chromiumSync.js [--init] [--sync] [--tag <ver>] [--target-os <os,...>]\n' +
    '                             [--remote <url>] [--nohooks] [--dry-run]\n' +
    '--remote is where the tag is fetched from; with --init it also points\n' +
    'the origin of the tree and .gclient at it.\n' +
    'an option takes the next argument as its value, or --name=<value>; a value\n' +
    'starting with - is taken only when it is a negative number.',
  SPEC = {
    '--init': [OPT_INIT, true],
    '--sync': [OPT_SYNC, true],
    '--dry-run': [OPT_IS_DRY, true],
    '--nohooks': [OPT_IS_HOOK, false],
    '--tag': [OPT_TAG],
    '--target-os': [OPT_OS],
    '--remote': [OPT_REMOTE]
  }

if (import.meta.main) {
  const [opt_li] = argTake(SPEC, USAGE)
  try {
    const [code, out] = await syncRun(ENGINE_DIR, opt_li)
    if (code !== 0) errExit(code, out, ': ')
  } catch (err) {
    errExit(ERR_IO, err.message)
  }
}
