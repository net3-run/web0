import { mkdtemp, rm } from 'node:fs/promises'
import { afterEach, expect } from 'bun:test'
import cmdRun from './cmd.js'
import { ROOT } from './path.js'

export const // Temporary directories of one test file, removed after each of its tests
  // together with a PATH a test moved. Call it while the test file loads:
  // the module is shared between test files, a hook is not. Returns a maker
  // of directories, `prefix` ends with a dash as mkdtemp wants it.
  testOf = (prefix = '') => {
    const dir_li = [],
      path = process.env.PATH
    afterEach(async () => {
      for (const dir of dir_li) await rm(dir, { recursive: true, force: true })
      dir_li.length = 0
      process.env.PATH = path
    })
    return async (own_prefix = prefix) => {
      const dir = await mkdtemp(own_prefix)
      dir_li.push(dir)
      return dir
    }
  },
  // `git` in a directory as a test needs it: a fixed identity, no signing,
  // and no `fatal` in the output of a call that is meant to work.
  // Returns [exit_code, output].
  gitOf =
    (cwd) =>
    async (...arg_li) => {
      const [code, out] = await cmdRun(
        [
          'git',
          '-c',
          'user.name=t',
          '-c',
          'user.email=t@t',
          '-c',
          'commit.gpgsign=false',
          ...arg_li
        ],
        cwd
      )
      expect(out).not.toContain('fatal')
      return [code, out.trim()]
    },
  // A script of the repository on the command line. Returns [exit_code,
  // output].
  scriptRun = (path, ...arg_li) =>
    cmdRun([process.execPath, path, ...arg_li], ROOT)
