#!/usr/bin/env -S bun
import { existsSync } from 'node:fs'
import { resolve } from 'node:path'
import { argTake, optOf } from './lib/arg.js'
import {
  SRC_DIR,
  STATE_PATH,
  TEMPLATE_DIR,
  VER_PATH,
  verRead
} from './lib/path.js'
import {
  ERR_IO,
  patchApply,
  patchCheck,
  patchRevert
} from './patch/lib/patchPlan.js'
import { ST_DRIFT, ST_NONE } from './patch/lib/ruleApply.js'
import { reportLi, ruleIdLi } from './patch/lib/patchReport.js'
import { ERR_RULE, moduleLi, ruleLi } from './patch/lib/ruleRegistry.js'

const USAGE =
    'usage: ./patch.js [--check | --apply | --revert] [--root <dir>] [--embed <dir>]\n' +
    '                  [--state <file>] [--tag <ver>] [--module <file>...]',
  // What to do with the tree.
  CMD = 1,
  CMD_CHECK = 1,
  CMD_APPLY = 2,
  CMD_REVERT = 3,
  // Options of a run, given as [OPT_* constant, value].
  OPT_ROOT_DIR = 2,
  OPT_TEMPLATE_DIR = 3,
  OPT_STATE_PATH = 4,
  OPT_TAG = 5,
  OPT_MODULE = 6, // given more than once
  SPEC = {
    '--check': [CMD, CMD_CHECK],
    '--apply': [CMD, CMD_APPLY],
    '--revert': [CMD, CMD_REVERT],
    '--root': [OPT_ROOT_DIR],
    '--embed': [OPT_TEMPLATE_DIR],
    '--state': [OPT_STATE_PATH],
    '--tag': [OPT_TAG],
    '--module': [OPT_MODULE]
  }

if (import.meta.main) {
  const [opt_li] = argTake(SPEC, USAGE),
    root_dir = resolve(optOf(opt_li, OPT_ROOT_DIR, SRC_DIR)),
    embed_dir = resolve(optOf(opt_li, OPT_TEMPLATE_DIR, TEMPLATE_DIR)),
    state_path = resolve(optOf(opt_li, OPT_STATE_PATH, STATE_PATH)),
    module_li = opt_li.flatMap(([key, value]) =>
      key === OPT_MODULE ? [value] : []
    )
  try {
    if (optOf(opt_li, CMD, CMD_CHECK) === CMD_REVERT) {
      const [code, out] = await patchRevert(root_dir, state_path)
      if (code === 0) {
        out.forEach((file) => console.log('- ' + file))
        console.log('patch: reverted ' + out.length)
      } else
        for (const [, file, reason] of out)
          console.log('✗ [' + code + '] ' + file + ': ' + reason)
      process.exit(code)
    }
    const [rule_li, err_li] = await ruleLi(moduleLi(module_li))
    for (const [code, id, reason] of err_li)
      console.log('✗ [' + code + '] ' + id + ': ' + reason)
    if (err_li.length) process.exit(ERR_RULE)
    if (optOf(opt_li, CMD, CMD_CHECK) === CMD_CHECK) {
      const [code, line_li] = await patchCheck(
        rule_li,
        root_dir,
        embed_dir,
        state_path
      )
      line_li.forEach((line) => console.log(line))
      process.exit(code)
    }
    const [code, { item_li }] = await patchApply(
      rule_li,
      root_dir,
      embed_dir,
      state_path,
      optOf(opt_li, OPT_TAG) ?? (existsSync(VER_PATH) ? await verRead() : '')
    )
    reportLi(item_li).forEach((line) => console.log(line))
    const applied_li = code === 0 ? ruleIdLi(item_li, ST_NONE) : []
    applied_li.forEach((id) => console.log('+ ' + id))
    console.log(
      code === 0
        ? 'patch: applied ' +
            applied_li.length +
            ', kept ' +
            (item_li.length - applied_li.length)
        : 'patch: nothing applied, ' +
            ruleIdLi(item_li, ST_DRIFT).length +
            ' drifted'
    )
    process.exit(code)
  } catch (err) {
    console.error('✗ [' + ERR_IO + '] ' + err.message)
    process.exit(ERR_IO)
  }
}
