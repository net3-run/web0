#!/usr/bin/env -S bun
import { resolve } from 'node:path'
import { argTake, errLiShow } from '../lib/arg.js'
import { ISSUE_DIR, ROOT } from '../lib/path.js'
import { cardScan, phaseLi } from './lib/issueCard.js'
import { planCheck, summaryCheck } from './lib/planCheck.js'

const USAGE = 'usage: ./tool/issuePlanCheck.js [issue_dir]'

if (import.meta.main) {
  const [, positional_li] = argTake({}, USAGE, 1),
    issue_dir = positional_li.length
      ? resolve(ROOT, positional_li[0])
      : ISSUE_DIR,
    card_li = await cardScan(issue_dir),
    err_li = [
      ...planCheck(card_li),
      ...(await summaryCheck(card_li, issue_dir))
    ],
    code = errLiShow(err_li)
  console.log(
    'plan: ' +
      card_li.length +
      ' cards in ' +
      (await phaseLi(issue_dir)).length +
      ' phase dirs, errors ' +
      err_li.length
  )
  process.exit(code)
}
