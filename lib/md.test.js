import { expect, test } from 'bun:test'
import { backtickLi, idLi, mdMarkRowLi, mdRowLi, sameLi } from './md.js'

test('a table row follows its link and ends with the table', () => {
  const md = [
    '# plan',
    '',
    '| 编号 | 主题 | 前置依赖 |',
    '|---|---|---|',
    '| 0201 | [first](./0201.md) | `0202` |',
    '| 0202 | second | 无 |',
    '',
    'after the table'
  ].join('\n')
  expect(mdRowLi(md, '| 编号 |')).toEqual([
    ['0201', './0201.md', '`0202`'],
    ['0202', 'second', '无']
  ])
  expect(mdRowLi(md, '| 没有 |')).toEqual([])
})

test('the rows of a marked table need both of its markers', () => {
  const md = [
    '<!-- plan start -->',
    '| a | b |',
    '|---|---|',
    '| 1 | 2 |',
    '<!-- plan end -->',
    '| a | b |',
    '|---|---|',
    '| 3 | 4 |',
    ''
  ].join('\n')
  expect(
    mdMarkRowLi(md, ['<!-- plan start -->', '<!-- plan end -->'], '| a |')
  ).toEqual([['1', '2']])
  expect(
    mdMarkRowLi(md, ['<!-- plan start -->', '<!-- none -->'], '| a |')
  ).toEqual([])
})

test('backtick names, card ids and lists of the same items', () => {
  expect(backtickLi('`a` and `b-c`, `./x/y.js:12`')).toEqual([
    'a',
    'b-c',
    './x/y.js:12'
  ])
  expect(idLi('`0202`、`0201`, 99')).toEqual(['0201', '0202'])
  // Order is aside, a duplicate makes the difference.
  expect(sameLi(['b', 'a'], ['a', 'b'])).toBe(true)
  expect(sameLi(['a', 'a'], ['a'])).toBe(false)
})
