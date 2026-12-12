#!/usr/bin/env -S bun
// Builds a plugin crate, places the dynamic library where the host looks for
// it, and writes the JSDoc stub of its page module (0309).

import { argTake, errExit } from '../lib/arg.js'
import {
  BUILD_ART,
  BUILD_DOC,
  BUILD_MODULE,
  BUILD_NAME,
  PLAN_DRY,
  PLAN_WATCH,
  SPEC,
  USAGE,
  buildOnce,
  dryText,
  planOf
} from './lib/pluginBuild.js'
import { watchRun } from './lib/pluginWatch.js'

if (import.meta.main) {
  const [opt_li] = argTake(SPEC, USAGE),
    [plan_code, plan] = planOf(opt_li)
  if (plan_code !== 0) errExit(plan_code, plan)
  if (plan[PLAN_DRY]) {
    console.log(dryText(plan))
    process.exit(0)
  }
  if (plan[PLAN_WATCH]) {
    await watchRun(plan)
    process.exit(0)
  }
  const [code, out] = await buildOnce(plan)
  if (code !== 0) errExit(code, out)
  console.log(
    'plugin ' + out[BUILD_NAME] + ' (web0:' + out[BUILD_MODULE] + ')'
  )
  if (out[BUILD_ART]) console.log('artifact: ' + out[BUILD_ART])
  console.log('js-doc: ' + out[BUILD_DOC])
}
