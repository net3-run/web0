// Markdown of the issue tree: the rows of a table, the names in backticks,
// the ids of a card.

export const MD_EXT = '.md',
  README = 'README.md',
  // `| a | [t](./x.md) | c |` -> ['a', './x.md', 'c']: a link target
  // replaces its cell so a row can be followed to what it names.
  mdRowLi = (md_text, head) => {
    const line_li = md_text.split('\n'),
      start = line_li.findIndex((line) => line.startsWith(head)),
      row_li = []
    if (start < 0) return row_li
    for (let idx = start + 2; idx < line_li.length; ++idx) {
      const line = line_li[idx]
      if (!line.startsWith('|')) break
      row_li.push(
        line
          .slice(1, -1)
          .split('|')
          .map((cell) => {
            const link = cell.match(/\[[^\]]*\]\(([^)]+)\)/)
            return (link ? link[1] : cell).trim()
          })
      )
    }
    return row_li
  },
  // Rows of the table that starts at `head`, between two markers of the text.
  mdMarkRowLi = (md_text, [start, end], head) => {
    const from = md_text.indexOf(start),
      to = md_text.indexOf(end)
    return from < 0 || to < from
      ? []
      : mdRowLi(md_text.slice(from + start.length, to), head)
  },
  // The names in backticks of a text.
  backtickLi = (text) => [...text.matchAll(/`([^`]+)`/g)].map((hit) => hit[1]),
  // The four digit ids of a text, sorted: the dependencies of a card.
  idLi = (text) =>
    [...text.matchAll(/\b(\d{4})\b/g)].map((hit) => hit[1]).sort(),
  // Whether two lists name the same items, order and duplicates aside.
  sameLi = (a_li, b_li) =>
    [...a_li].sort().join('|') === [...b_li].sort().join('|')
