#!/usr/bin/env -S bun
import { existsSync } from 'node:fs'
import { join } from 'node:path'
import read from '@1-/read'
import { argTake, errLiShow, optOf } from '../lib/arg.js'
import { ISSUE_DIR, SRC_DIR } from '../lib/path.js'
import {
  FEATURE_LI,
  IMPLY_LI,
  LINK_LI,
  PRESET_LI,
  iosBanNameLi,
  nameLi,
  presetNameLi
} from '../script/lib/featureTable.js'
import { cardScan } from './lib/issueCard.js'
import {
  ERR_ARG_UNREAD,
  argNameLi,
  argReadSet,
  argUnreadLi,
  argWarnLi,
  genCheckLi,
  implyCheck,
  presetCheck,
  tableCheck
} from './lib/featureCheck.js'

const USAGE = 'usage: ./tool/featureMatrixCheck.js [--strict]',
  OPT_IS_STRICT = 1

if (import.meta.main) {
  const [opt_li] = argTake({ '--strict': [OPT_IS_STRICT, true] }, USAGE),
    is_strict = optOf(opt_li, OPT_IS_STRICT, false),
    index_md = await read(join(ISSUE_DIR, 'index.md')),
    name_set = new Set(nameLi(FEATURE_LI)),
    // Without a source tree there is no BUILD.gn or .gni to read an
    // argument in: the step is skipped, not failed.
    unread_li = existsSync(SRC_DIR)
      ? argUnreadLi(
          FEATURE_LI,
          LINK_LI,
          await argReadSet(SRC_DIR, argNameLi(FEATURE_LI, LINK_LI))
        )
      : [],
    arg_err_li = is_strict
      ? unread_li.map(([feature, name_li]) => [
          ERR_ARG_UNREAD,
          feature,
          name_li.join(', ')
        ])
      : [],
    matrix_err_li = [
      ...tableCheck(index_md, FEATURE_LI, await cardScan()),
      ...presetCheck(
        index_md,
        PRESET_LI,
        IMPLY_LI,
        new Set(iosBanNameLi(FEATURE_LI)),
        name_set
      ),
      ...implyCheck(IMPLY_LI, name_set, new Set(presetNameLi(FEATURE_LI))),
      ...(await genCheckLi())
    ],
    err_li = [...matrix_err_li, ...arg_err_li],
    code = errLiShow(err_li)
  // A warning: the arguments are set but no upstream file reads them, and
  // the matrix still holds. `--strict` turns them into errors.
  if (!is_strict) argWarnLi(unread_li).forEach((line) => console.log(line))
  console.log('feature: errors ' + err_li.length)
  process.exit(
    matrix_err_li.length || !arg_err_li.length ? code : ERR_ARG_UNREAD
  )
}
