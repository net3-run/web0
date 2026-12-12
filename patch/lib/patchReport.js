import { ERR_DRIFT, ST_DRIFT } from './ruleApply.js'

// The report of a plan: the rules that drifted, with the lines around what
// their anchor matched and the lines the anchor may have moved to.

const PAD = 3, // context lines before and after a hit
  // The line a character index of a text sits on.
  lineNo = (text, index) => text.slice(0, index).split('\n').length,
  // `pad` lines around a hit, `>` marks the lines the hit covers.
  ctxLi = (text, hit, pad = PAD) => {
    const line_li = text.split('\n'),
      from = lineNo(text, hit.index),
      to =
        from +
        text.slice(hit.index, hit.index + hit.length).split('\n').length -
        1,
      first = Math.max(1, from - pad),
      last = Math.min(line_li.length, to + pad),
      width = String(last).length
    return line_li.slice(first - 1, last).map((line, idx) => {
      const no = first + idx
      return (
        (no >= from && no <= to ? '>' : ' ') +
        ' ' +
        String(no).padStart(width) +
        ' | ' +
        line
      )
    })
  },
  // A candidate line of a drift: where the anchor may be now, and how much
  // it has in common with it.
  candShow = ([line, score, text]) =>
    '  ~ ' + score.toFixed(2) + ' line ' + line + ' | ' + text

export const // Why a rule with an anchor drifted.
  driftReason = (rule, hit_li) =>
    hit_li.length === 0
      ? 'anchor not found'
      : hit_li.length !== (rule.expect ?? 1)
        ? 'expect ' + (rule.expect ?? 1) + ', hit ' + hit_li.length
        : 'patched at some hits only',
  // Lines of the rules of a plan that drifted, empty when none did.
  //   item_li: one { rule, state, text, hit_li, reason, cand_li } per rule in
  //            rule order; `text` is what the rule was judged on, `cand_li`
  //            the lines its anchor may have moved to.
  reportLi = (item_li) =>
    item_li.flatMap(({ rule, state, text, hit_li, reason, cand_li = [] }) => {
      if (state !== ST_DRIFT) return []
      return [
        '✗ [' + ERR_DRIFT + '] ' + rule.id + ' ' + rule.file,
        // A string anchor may hold newlines: quoted it stays on one line.
        '  anchor ' +
          (typeof rule.anchor === 'string'
            ? JSON.stringify(rule.anchor)
            : String(rule.anchor)),
        '  ' + reason
      ].concat(
        hit_li.flatMap((hit) => ctxLi(text, hit).map((line) => '  ' + line)),
        cand_li.map(candShow)
      )
    }),
  // Rule ids of a plan in a state.
  ruleIdLi = (item_li, state) =>
    item_li.filter((item) => item.state === state).map((item) => item.rule.id),
  // What upstream changed in the files the patches cover between `tag` and
  // HEAD, from the output of `git diff`.
  upstreamReportLi = (tag, file_li, text, is_full) => {
    const body = text.trim()
    return [
      'upstream ' +
        tag +
        '..HEAD, patched files ' +
        file_li.length +
        (is_full ? ', full diff' : ''),
      ...(body ? body.split('\n') : ['no change in the patched files'])
    ]
  }
