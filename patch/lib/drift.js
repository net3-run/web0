// Where a rule should look once its anchor no longer matches: the closest
// windows of the file, by token Jaccard. A candidate only points at the line
// upstream moved; no rule is rewritten here.

const // Identifier tokens, lower case: a changed name lowers the overlap, a
  // changed space or quote does not.
  TOKEN_RE = /[a-z0-9_]+/g,
  tokenSet = (text) => new Set(text.toLowerCase().match(TOKEN_RE) ?? []),
  // A regex anchor only matches by its pattern text.
  anchorText = (anchor) =>
    typeof anchor === 'string' ? anchor : anchor.source,
  // The id of a token, one table for the process: a token interned once is a
  // number the window counts move by, not a string hashed at every window.
  id_of = new Map(),
  idOf = (token) => {
    let id = id_of.get(token)
    if (id === undefined) {
      id = id_of.size
      id_of.set(token, id)
    }
    return id
  },
  // Keeps the `total` best candidates, best first: a candidate takes the
  // place it sorts to and the last of a full list drops out. The order is
  // the one a full sort by score, then line, keeps.
  topKeep = (top_li, cand, total) => {
    const at = top_li.findIndex(
      (held) =>
        held[CAND_SCORE] < cand[CAND_SCORE] ||
        (held[CAND_SCORE] === cand[CAND_SCORE] &&
          held[CAND_LINE] > cand[CAND_LINE])
    )
    if (at < 0) {
      if (top_li.length < total) top_li.push(cand)
      return
    }
    top_li.splice(at, 0, cand)
    if (top_li.length > total) top_li.pop()
  }

export const CAND_LINE = 0, // 1-based line the window starts on
  CAND_SCORE = 1, // similarity of the anchor to the window, 0 to 1
  CAND_TEXT = 2, // the lines of the window
  // The `total` closest windows of `text` to `anchor`, best first. A window
  // is as many lines as the anchor, so a multi-line anchor that moved by one
  // line still finds its place. The lines are tokenized once, and each step
  // of the window moves the counts of one line in or out: the distinct
  // tokens of the window, its non-blank lines and the anchor tokens it
  // holds. Only the windows that survive the bounded choice join to text.
  // Blank windows are left out; the score only ranks, a candidate is never
  // applied.
  candLi = (text, anchor, total = 3) => {
    const anchor_text = anchorText(anchor).replace(/\n+$/, ''),
      anchor_set = tokenSet(anchor_text),
      win_n = anchor_text.split('\n').length,
      line_li = text.split('\n'),
      token_li = line_li.map((line) =>
        (line.toLowerCase().match(TOKEN_RE) ?? []).map(idOf)
      ),
      live_li = line_li.map((line) => line.trim() !== ''),
      // One counter per token of the file, and the flag of an anchor token.
      count_li = new Int32Array(id_of.size),
      flag_li = new Uint8Array(id_of.size)
    for (const token of anchor_set) {
      const id = id_of.get(token)
      if (id !== undefined) flag_li[id] = 1
    }
    const top_li = []
    let live_n = 0,
      size_n = 0,
      same_n = 0
    const lineIn = (idx) => {
        for (const id of token_li[idx]) {
          if (count_li[id] === 0) {
            ++size_n
            if (flag_li[id]) ++same_n
          }
          ++count_li[id]
        }
        if (live_li[idx]) ++live_n
      },
      lineOut = (idx) => {
        for (const id of token_li[idx]) {
          if (--count_li[id] === 0) {
            --size_n
            if (flag_li[id]) --same_n
          }
        }
        if (live_li[idx]) --live_n
      }
    // The lines of the first window but the last, the loop slides the last
    // one in. A file shorter than the anchor holds no window at all.
    for (let idx = 0; idx < win_n - 1 && idx < line_li.length; ++idx)
      lineIn(idx)
    for (let idx = 0; idx + win_n <= line_li.length; ++idx) {
      // The line that slides in at the end of the window, and the one that
      // slides out of its start.
      lineIn(idx + win_n - 1)
      if (idx > 0) lineOut(idx - 1)
      if (live_n === 0) continue
      const score =
        same_n === 0 ? 0 : same_n / (anchor_set.size + size_n - same_n)
      // The lines only move forward: with the list full, a candidate no
      // better than the score of its last cannot take a place in it.
      if (top_li.length === total && score <= top_li[total - 1][CAND_SCORE])
        continue
      topKeep(top_li, [idx + 1, score, idx], total)
    }
    return top_li.map(([line, score, at]) => [
      line,
      score,
      line_li.slice(at, at + win_n).join('\n')
    ])
  }
