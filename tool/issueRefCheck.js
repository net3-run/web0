#!/usr/bin/env -S bun
import { argTake, errLiShow, optOf } from '../lib/arg.js'
import { ISSUE_DIR, ROOT } from '../lib/path.js'
import { issueRefCheck } from './lib/refCheck.js'

const USAGE =
    'usage: ./tool/issueRefCheck.js [-s|--strict] [-v|--verbose] [issue_dir_or_file...]',
  // Options of a run, given as [OPT_* constant, value].
  OPT_IS_STRICT = 1, // a pending path fails the check
  OPT_IS_VERBOSE = 2, // the pending paths are listed
  SPEC = {
    '-s': [OPT_IS_STRICT, true],
    '--strict': [OPT_IS_STRICT, true],
    '-v': [OPT_IS_VERBOSE, true],
    '--verbose': [OPT_IS_VERBOSE, true]
  }

if (import.meta.main) {
  const [opt_li, target_li] = argTake(SPEC, USAGE, Infinity),
    { bad_li, pending_li, file_total, ref_total } = await issueRefCheck(
      target_li.length > 0 ? target_li : [ISSUE_DIR],
      ROOT,
      optOf(opt_li, OPT_IS_STRICT, false)
    ),
    // An error names its file and its line as one place.
    line = ([code, where, at, ...rest_li]) => [
      code,
      rest_li.length ? where + ':' + at : where,
      ...rest_li
    ],
    code = errLiShow(bad_li.map(line))
  if (optOf(opt_li, OPT_IS_VERBOSE, false))
    errLiShow(pending_li.map(line), ROOT, '… ')
  console.log(
    'ref: ' +
      ref_total +
      ' in ' +
      file_total +
      ' files, bad ' +
      bad_li.length +
      ', pending ' +
      pending_li.length
  )
  process.exit(code)
}
