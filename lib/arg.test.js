import { expect, test } from 'bun:test'
import { argParse, errLiShow, optOf } from './arg.js'

// An option table as a script writes it: a switch with a value of its own, a
// repeatable option and a plain one.
const CMD = 1,
  OPT_INCLUDE = 2,
  OPT_OUT = 3,
  SPEC = {
    '--check': [CMD, 1],
    '--apply': [CMD, 2],
    '--include': [OPT_INCLUDE],
    '--out': [OPT_OUT]
  }

test('a switch carries its value, an option takes the next argument or the = form', () => {
  const [opt_li, positional_li, bad] = argParse(
    ['--apply', '--include', 'a', 'x.md', '--out', 'b', '--include=-c'],
    SPEC
  )
  expect(bad).toBe('')
  expect(positional_li).toEqual(['x.md'])
  // A value behind `=` may start with a dash; a bare one is another option.
  expect(opt_li).toEqual([
    [CMD, 2],
    [OPT_INCLUDE, 'a'],
    [OPT_OUT, 'b'],
    [OPT_INCLUDE, '-c']
  ])
  expect(argParse(['--include', '-c'], SPEC)[2]).toBe(
    '--include needs a value'
  )
})

test('the last occurrence wins, a repeatable option keeps every one', () => {
  const [opt_li] = argParse(
    ['--check', '--apply', '--include', 'a', '--include', 'b'],
    SPEC
  )
  expect(optOf(opt_li, CMD)).toBe(2)
  expect(optOf(opt_li, OPT_OUT, 'none')).toBe('none')
  expect(
    opt_li.flatMap(([key, value]) => (key === OPT_INCLUDE ? [value] : []))
  ).toEqual(['a', 'b'])
})

test('an unknown option or one without its value is named', () => {
  expect(argParse(['--apply', '--bogus'], SPEC)[2]).toBe('--bogus')
  expect(argParse(['--out'], SPEC)[2]).toBe('--out needs a value')
  // An inherited key of the object prototype is no option.
  expect(argParse(['--toString'], SPEC)[2]).toBe('--toString')
  expect(argParse(['toString'], SPEC)[1]).toEqual(['toString'])
})

test('errLiShow prints a path relative to its root to stderr and returns the code', () => {
  const line_li = [],
    err = console.error
  console.error = (line) => line_li.push(line)
  const code = errLiShow(
      [
        [2, '/repo/issue/x.md', 'a', 'b'],
        [3, 'name.md'],
        [4, '/repo/issue/y.md']
      ],
      '/repo'
    ),
    ok = errLiShow([], '/repo')
  console.error = err
  expect([code, ok]).toEqual([1, 0])
  expect(line_li).toEqual([
    '✗ [2] issue/x.md: a: b',
    '✗ [3] name.md',
    '✗ [4] issue/y.md'
  ])
})
