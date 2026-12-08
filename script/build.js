#!/usr/bin/env -S bun
import { argTake, errExit, optOf } from '../lib/arg.js'
import { hostTriple } from '../lib/host.js'
import {
  ERR_IO,
  ERR_TOOL,
  OPT_TARGET_LI,
  buildGo,
  buildPlan
} from './lib/build.js'
import {
  GN_SPEC,
  GN_USAGE_OPT,
  OPT_IS_DRY,
  OPT_TARGET_TRIPLE,
  featureLi
} from './lib/gnRun.js'

const USAGE = 'usage: ./script/build.js' + GN_USAGE_OPT + ' [ninja_target...]'

if (import.meta.main) {
  // The positional arguments are the ninja targets beside the client.
  const [opt_li, target_li] = argTake(GN_SPEC, USAGE, Infinity),
    is_dry = optOf(opt_li, OPT_IS_DRY, false)
  try {
    const [code, out] = await buildPlan(
      optOf(opt_li, OPT_TARGET_TRIPLE) ?? hostTriple(),
      featureLi(opt_li),
      [...opt_li, ...target_li.map((target) => [OPT_TARGET_LI, target])]
    )
    // The tools are not there before the source tree is.
    if (code === ERR_TOOL)
      errExit(
        code,
        out + ': sync the source tree first, see bun script/chromiumSync.js'
      )
    if (code !== 0) errExit(code, out)
    // A build takes hours: where it builds is known before its first step.
    console.log('build key: ' + out.build_key)
    console.log('args: ' + out.out_dir + '/args.gn')
    console.log('ninja: ' + (is_dry ? out.cmd_li.join(' ') : out.cmd_li[0]))
    if (is_dry) process.exit(0)
    const [go_code, go_out] = await buildGo(out)
    if (go_code !== 0) errExit(go_code, 'ninja exited with ' + go_out)
  } catch (err) {
    errExit(ERR_IO, err.message)
  }
}
