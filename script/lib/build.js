import { existsSync } from 'node:fs'
import { join, relative, resolve } from 'node:path'
import cmdRun from '../../lib/cmd.js'
import { optOf } from '../../lib/arg.js'
import { OUT_DIR, ROOT, SRC_DIR } from '../../lib/path.js'
import { OPT_IS_DRY, OPT_OUT_DIR, OPT_SRC_DIR, gnRun } from './gnRun.js'

// One build of one feature set: the `args.gn` of `gnRun`, then ninja on the
// targets that were named. Both tools are the ones of the source tree, never
// a copy of the PATH: the two ninjas write build logs of different versions,
// and the newer one drops what the older wrote, a few steps become a full
// rebuild.

const // The ninja of the tree, relative to its root.
  NINJA = join('third_party', 'ninja', 'ninja'),
  // What the shell of a host exports for a Go of its own. The tree carries
  // the Go of its release, the two together fail the source generation of
  // Dawn.
  GO_KEY_LI = ['GOROOT', 'GOTOOLCHAIN']

export const ERR_TOOL = 6, // the tree carries no ninja: it is not synced
  ERR_BUILD = 7, // ninja failed
  ERR_IO = 8, // a file or a command failed
  // Options of a run, given as [OPT_* constant, value].
  OPT_TARGET_LI = 9, // a ninja target, the client by default
  // The targets of a build that names none.
  DEFAULT_TARGET_LI = ['web0:web0'],
  // The environment of a build: the one of the shell, without the Go of the
  // host.
  buildEnv = (env) => {
    const out = { ...env }
    for (const key of GO_KEY_LI) delete out[key]
    return out
  },
  // The ninja targets of a build: the client, then the ones named. Not the
  // `targetLi` of gnArg.js, which splits a target triple.
  ninjaTargetLi = (opt_li) => [
    ...DEFAULT_TARGET_LI,
    ...opt_li.flatMap(([key, value]) =>
      key === OPT_TARGET_LI ? value.split(',') : []
    )
  ],
  // What a build is going to be. Returns [0, { build_key, text, out_dir,
  // cmd_li }] or an error tuple of `gnRun`; `cmd_li` is the command line of
  // ninja. A dry run names the tools without needing them in the tree.
  buildPlan = async (target_triple, name_li, opt_li = []) => {
    const [code, out] = await gnRun(target_triple, name_li, opt_li)
    if (code !== 0) return [code, out]
    const ninja = join(resolve(optOf(opt_li, OPT_SRC_DIR, SRC_DIR)), NINJA),
      out_dir =
        out.out_dir ||
        resolve(optOf(opt_li, OPT_OUT_DIR, OUT_DIR), out.build_key),
      cmd_li = [ninja, '-C', out_dir, ...ninjaTargetLi(opt_li)]
    if (!optOf(opt_li, OPT_IS_DRY, false) && !existsSync(ninja))
      return [ERR_TOOL, relative(ROOT, ninja)]
    return [0, { ...out, out_dir, cmd_li }]
  },
  // Runs the ninja of a plan, its output goes straight to the terminal.
  // Returns [0, ''] or an error tuple.
  buildGo = async ({ cmd_li }) => {
    const [code] = await cmdRun(cmd_li, ROOT, true, buildEnv(process.env))
    return code === 0 ? [0, ''] : [ERR_BUILD, code]
  }
