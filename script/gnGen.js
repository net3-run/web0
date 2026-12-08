#!/usr/bin/env -S bun
import { join, relative } from 'node:path'
import write from '@3-/write'
import { argTake, errExit, optOf } from '../lib/arg.js'
import { hostTriple } from '../lib/host.js'
import { ROOT } from '../lib/path.js'
import { GEN_LI } from './lib/gnArg.js'
import {
  ERR_GN,
  GN_SPEC,
  GN_USAGE_OPT,
  OPT_IS_DRY,
  OPT_IS_GEN,
  OPT_TARGET_TRIPLE,
  featureLi,
  gnRun
} from './lib/gnRun.js'

const USAGE =
    'usage: ./script/gnGen.js --gen\n' +
    '       ./script/gnGen.js' +
    GN_USAGE_OPT,
  SPEC = { '--gen': [OPT_IS_GEN, true], ...GN_SPEC }

if (import.meta.main) {
  const [opt_li] = argTake(SPEC, USAGE)
  if (optOf(opt_li, OPT_IS_GEN, false)) {
    // Every text first: a table the generator refuses leaves the files as
    // they were, not half of the three written.
    const text_li = GEN_LI.map(([path, text]) => [path, text()])
    for (const [path, text] of text_li) await write(path, text)
    console.log(
      'gen: ' + GEN_LI.map(([path]) => relative(ROOT, path)).join(', ')
    )
    process.exit(0)
  }
  try {
    const [code, out] = await gnRun(
      optOf(opt_li, OPT_TARGET_TRIPLE) ?? hostTriple(),
      featureLi(opt_li),
      opt_li
    )
    if (code !== 0) errExit(code, out)
    console.log('build key: ' + out.build_key)
    if (optOf(opt_li, OPT_IS_DRY, false)) process.stdout.write(out.text)
    else console.log('args: ' + join(out.out_dir, 'args.gn'))
  } catch (err) {
    errExit(ERR_GN, err.message)
  }
}
