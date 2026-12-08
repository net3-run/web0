#!/usr/bin/env -S bun
import { join, relative } from 'node:path'
import write from '@3-/write'
import { argTake, optOf } from '../lib/arg.js'
import { hostTriple } from '../lib/host.js'
import { ROOT } from '../lib/path.js'
import { GNI_LI } from './lib/gnArg.js'
import {
  ERR_GN,
  OPT_CC_WRAPPER,
  OPT_FEATURES,
  OPT_IS_DRY,
  OPT_IS_GNI,
  OPT_OUT_DIR,
  OPT_SRC_DIR,
  OPT_TARGET_TRIPLE,
  OPT_VER,
  gnRun
} from './lib/gnRun.js'

const USAGE =
    'usage: ./script/gnGen.js --gni\n' +
    '       ./script/gnGen.js [--dry-run] [--target <triple>]\n' +
    '                        [--features <a,b,...>] [--cc-wrapper <name>] [--no-cc-wrapper]\n' +
    '                        [--ver <tag>] [--out <dir>] [--src <dir>]',
  SPEC = {
    '--gni': [OPT_IS_GNI, true],
    '--dry-run': [OPT_IS_DRY, true],
    '--no-cc-wrapper': [OPT_CC_WRAPPER, ''],
    '--target': [OPT_TARGET_TRIPLE],
    '--features': [OPT_FEATURES],
    '--cc-wrapper': [OPT_CC_WRAPPER],
    '--ver': [OPT_VER],
    '--out': [OPT_OUT_DIR],
    '--src': [OPT_SRC_DIR]
  }

if (import.meta.main) {
  const [opt_li] = argTake(SPEC, USAGE)
  if (optOf(opt_li, OPT_IS_GNI, false)) {
    for (const [path, text] of GNI_LI) await write(path, text())
    console.log(
      'gni: ' + GNI_LI.map(([path]) => relative(ROOT, path)).join(', ')
    )
    process.exit(0)
  }
  try {
    const [code, out] = await gnRun(
      optOf(opt_li, OPT_TARGET_TRIPLE) ?? hostTriple(),
      (optOf(opt_li, OPT_FEATURES) ?? '').split(',').filter(Boolean),
      opt_li
    )
    if (code !== 0) {
      console.error('✗ [' + code + '] ' + [].concat(out).join(', '))
      process.exit(code)
    }
    console.log('build key: ' + out.build_key)
    if (optOf(opt_li, OPT_IS_DRY, false)) process.stdout.write(out.text)
    else console.log('args: ' + join(out.out_dir, 'args.gn'))
  } catch (err) {
    console.error('✗ [' + ERR_GN + '] ' + err.message)
    process.exit(ERR_GN)
  }
}
