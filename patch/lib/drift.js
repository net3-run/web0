// Where a rule should look once its anchor no longer matches: the closest
// windows of the file, by token Jaccard. A candidate only points at the line
// upstream moved; no rule is rewritten here.

const // Identifier tokens, lower case: a changed name lowers the overlap, a
  // changed space or quote does not.
  TOKEN_RE = /[a-z0-9_]+/g,
  tokenSet = (text) => new Set(text.toLowerCase().match(TOKEN_RE) ?? []),
  // The tokens two texts share over every token of the two.
  overlap = (a_set, b_set) => {
    const same_n = [...a_set].filter((token) => b_set.has(token)).length
    // A line of punctuation only has no token in common with anything.
    return same_n === 0 ? 0 : same_n / (a_set.size + b_set.size - same_n)
  },
  // A regex anchor only matches by its pattern text.
  anchorText = (anchor) => (typeof anchor === 'string' ? anchor : anchor.source)

export const CAND_LINE = 0, // 1-based line the window starts on
  CAND_SCORE = 1, // similarity of the anchor to the window, 0 to 1
  CAND_TEXT = 2, // the lines of the window
  // The `total` closest windows of `text` to `anchor`, best first. A window
  // is as many lines as the anchor, so a multi-line anchor that moved by one
  // line still finds its place. Blank windows are left out; the score only
  // ranks, a candidate is never applied.
  candLi = (text, anchor, total = 3) => {
    const anchor_text = anchorText(anchor).replace(/\n+$/, ''),
      anchor_set = tokenSet(anchor_text),
      win_n = anchor_text.split('\n').length,
      line_li = text.split('\n'),
      cand_li = []
    for (let idx = 0; idx + win_n <= line_li.length; ++idx) {
      const win_text = line_li.slice(idx, idx + win_n).join('\n')
      if (!win_text.trim()) continue
      cand_li.push([idx + 1, overlap(anchor_set, tokenSet(win_text)), win_text])
    }
    return cand_li
      .sort(
        (a, b) => b[CAND_SCORE] - a[CAND_SCORE] || a[CAND_LINE] - b[CAND_LINE]
      )
      .slice(0, total)
  }
