#!/usr/bin/env -S bun
import { join } from 'node:path'
import read from '@1-/read'
import { argTake, errLiShow } from '../lib/arg.js'
import { ISSUE_DIR } from '../lib/path.js'
import {
  FEATURE_LI,
  IMPLY_LI,
  PRESET_LI,
  iosBanNameLi,
  nameLi,
  presetNameLi
} from '../script/lib/featureTable.js'
import { cardScan } from './lib/issueCard.js'
import {
  gniCheckLi,
  implyCheck,
  presetCheck,
  tableCheck
} from './lib/featureCheck.js'

const USAGE = 'usage: ./tool/featureMatrixCheck.js'

if (import.meta.main) {
  argTake({}, USAGE)
  const index_md = await read(join(ISSUE_DIR, 'index.md')),
    name_set = new Set(nameLi(FEATURE_LI)),
    err_li = [
      ...tableCheck(index_md, FEATURE_LI, await cardScan()),
      ...presetCheck(
        index_md,
        PRESET_LI,
        IMPLY_LI,
        new Set(iosBanNameLi(FEATURE_LI)),
        name_set
      ),
      ...implyCheck(IMPLY_LI, name_set, new Set(presetNameLi(FEATURE_LI))),
      ...(await gniCheckLi())
    ],
    code = errLiShow(err_li)
  console.log('feature: errors ' + err_li.length)
  process.exit(code)
}
