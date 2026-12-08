import { isAbsolute, relative } from 'node:path'
import { ROOT } from './path.js'

// The command line of a script: its options, its usage and its failures.

const ERR_FAIL = 1 // the exit code of a check once any error was found

// Prints the usage and exits on `--help` or `-h`.
const usageShow = (arg_li, usage) => {
  if (!arg_li.includes('--help') && !arg_li.includes('-h')) return
  console.log(usage)
  process.exit(0)
}

export const ERR_ARGS = 1, // unknown option or a missing value
  // The value of an option of a run, `[OPT_* constant, value]` pairs. Given
  // twice, the last one wins.
  optOf = (opt_li, key, fallback) =>
    opt_li.findLast(([name]) => name === key)?.[1] ?? fallback,
  // Parses `arg_li` against `spec`, option name -> item. An item of two
  // places is a switch and goes into the result as it is, `[OPT_* constant,
  // value]`; an item of one place is an option that takes the next argument
  // as its value. Anything else is positional, a `-` in front is unknown.
  // Returns [opt_li, positional_li, bad]: `opt_li` holds one pair per
  // occurrence, so a repeatable option keeps every one; `bad` names an
  // unknown option or one without its value, '' when the line is fine.
  argParse = (arg_li, spec) => {
    const opt_li = [],
      positional_li = []
    for (let idx = 0; idx < arg_li.length; ++idx) {
      const arg = arg_li[idx],
        // hasOwn keeps inherited keys like `toString` out of the spec.
        item = Object.hasOwn(spec, arg) ? spec[arg] : ''
      if (!item) {
        if (arg.startsWith('-')) return [opt_li, positional_li, arg]
        positional_li.push(arg)
        continue
      }
      if (item.length === 2) {
        opt_li.push(item)
        continue
      }
      const value = arg_li[++idx]
      if (value === undefined)
        return [opt_li, positional_li, arg + ' needs a value']
      opt_li.push([item[0], value])
    }
    return [opt_li, positional_li, '']
  },
  // Takes the command line of a script: the usage on `--help`, `ERR_ARGS` on
  // an unknown option, on one without its value or on more positional
  // arguments than `positional_total` allows, `Infinity` for any number.
  // Returns [opt_li, positional_li].
  argTake = (spec, usage, positional_total = 0) => {
    const arg_li = Bun.argv.slice(2)
    usageShow(arg_li, usage)
    const [opt_li, positional_li, bad] = argParse(arg_li, spec)
    if (bad || positional_li.length > positional_total) {
      console.error(
        'unknown option: ' +
          (bad || positional_li[positional_total]) +
          '\n' +
          usage
      )
      process.exit(ERR_ARGS)
    }
    return [opt_li, positional_li]
  },
  // Prints the failure of a run, `[code, out]`: one line behind the mark,
  // the parts of `out` joined by `sep`. Exits with the code.
  errExit = (code, out, sep = ', ') => {
    console.error('✗ [' + code + '] ' + [].concat(out).join(sep))
    process.exit(code)
  },
  // Prints every error tuple of a check, `[code, where, ...data]`, a path
  // relative to `root_dir`, each line behind `mark`. Returns the exit code.
  errLiShow = (err_li, root_dir = ROOT, mark = '✗ ') => {
    for (const [code, where, ...data_li] of err_li)
      console.log(
        mark +
          '[' +
          code +
          '] ' +
          (isAbsolute(where) ? relative(root_dir, where) : where) +
          (data_li.length ? ': ' + data_li.join(': ') : '')
      )
    return err_li.length > 0 ? ERR_FAIL : 0
  }
