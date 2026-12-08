import { existsSync, lstatSync } from 'node:fs'
import { mkdir, readlink, symlink } from 'node:fs/promises'
import { join, relative, resolve } from 'node:path'
import read from '@1-/read'
import write from '@3-/write'
import cmdRun from '../../lib/cmd.js'
import { depotFind } from '../../lib/depot.js'
import { hostOs } from '../../lib/host.js'
import { optOf } from '../../lib/arg.js'
import { ROOT } from '../../lib/path.js'
import { ERR_OS, gclientText, stepLi, targetOsLi } from './syncPlan.js'

// Brings `engine/` to the release tag of `engine/chromium.ver`: the plan of
// `syncPlan.js`, run with its output on the terminal.

const // `embed/` becomes //blink_webview of the build graph through this link in
  // the source root: GN cannot mount a directory outside of it.
  LINK_NAME = 'blink_webview',
  LINK_TARGET = '../../embed',
  ERR_CMD = 6, // a git or gclient command failed
  // Where depot_tools comes from, for a machine that has none.
  GCLIENT_DOC =
    'https://chromium.googlesource.com/chromium/src/+/main/docs/linux/build_instructions.md',
  // A release tag, four numbers: one version names several commits,
  // `refs/tags/<ver>` is the one that was released.
  VER_RE = /^\d+\.\d+\.\d+\.\d+$/,
  // Commands of `--init` for the tree as it is: [command, directory], the
  // directory relative to `engine/`. A checkout keeps its history, only the
  // remote follows `--remote`.
  initCmdLi = async (engine_dir, remote) => {
    const src_dir = join(engine_dir, 'src'),
      // `git fetch` and `git pull` recurse into a submodule by default. The
      // tree is shallow: a commit of the history that points at a commit the
      // tree lacks sends them to the remote of the whole Chromium history.
      // Only the local config of the superproject stops that, the key is not
      // read from `.gitmodules`. `--local` keeps it out of the global config.
      no_recurse = [
        ['git', 'config', '--local', 'fetch.recurseSubmodules', 'false'],
        '..'
      ],
      // The directory of `engine/` is the superproject of the tree where it
      // carries the submodule.
      super_li = existsSync(join(engine_dir, '..', '.gitmodules'))
        ? [no_recurse]
        : []
    if (!existsSync(join(src_dir, '.git')))
      return [
        [['git', '-c', 'init.defaultBranch=main', 'init', '--quiet'], 'src'],
        [['git', 'remote', 'add', 'origin', remote], 'src'],
        ...super_li
      ]
    const [code, url] = await cmdRun(
      ['git', 'remote', 'get-url', 'origin'],
      src_dir
    )
    return code === 0 && url.trim() === remote
      ? super_li
      : [[['git', 'remote', 'set-url', 'origin', remote], 'src'], ...super_li]
  },
  // The link of the source root to `embed/`. `git clean` of a sync removes an
  // untracked link, so a sync puts it back. A path of that name which is not
  // the link is left alone and reported.
  // Returns [0, ''] or [ERR_LINK, path].
  linkEnsure = async (src_dir) => {
    const link_path = join(src_dir, LINK_NAME),
      stat = lstatSync(link_path, { throwIfNoEntry: false })
    if (stat === undefined) await symlink(LINK_TARGET, link_path)
    else if (
      !stat.isSymbolicLink() ||
      (await readlink(link_path)) !== LINK_TARGET
    )
      return [ERR_LINK, link_path]
    return [0, '']
  }

export const CHROMIUM_GIT = 'https://atomgit.com/net3/chromium.git',
  ERR_VER = 3, // the tag is not four numbers
  ERR_NO_GCLIENT = 4, // gclient is not on PATH
  ERR_TAG = 5, // HEAD of the source tree is not the tag
  ERR_LINK = 7, // the path of the link is something else
  // Options of a run, given as [OPT_* constant, value].
  OPT_INIT = 1, // create the source tree, the link and .gclient
  OPT_SYNC = 2, // bring the tree to the tag, the dependencies and the hooks
  OPT_TAG = 3, // the release tag, `engine/chromium.ver` by default; it is pinned
  OPT_OS = 4, // extra target_os values of .gclient, comma separated
  OPT_REMOTE = 5, // git remote of the source tree, `--init` applies it
  OPT_IS_HOOK = 6, // false skips `gclient runhooks`
  OPT_IS_DRY = 7, // print `.gclient` and every command, touch nothing
  // Whether HEAD of the source tree is the tag: [0, commit, commit] or
  // [ERR_TAG, HEAD, tag commit].
  tagCheck = async (src_dir, tag) => {
    const [head_code, head_out] = await cmdRun(
        ['git', 'rev-parse', 'HEAD'],
        src_dir
      ),
      [tag_code, tag_out] = await cmdRun(
        ['git', 'rev-parse', 'refs/tags/' + tag + '^{commit}'],
        src_dir
      ),
      // A failed rev-parse prints an error where the commit would be.
      head = head_code === 0 ? head_out.trim() : '(no HEAD)',
      commit = tag_code === 0 ? tag_out.trim() : '(no tag)'
    return head_code === 0 && tag_code === 0 && head === commit
      ? [0, head, commit]
      : [ERR_TAG, head, commit]
  },
  // The gclient of the tree once DEPS brought it, before that the one on
  // PATH. Returns '' when there is none.
  gclientFind = (engine_dir) => depotFind(engine_dir, 'gclient'),
  // Brings `engine/` to the release tag of `engine/chromium.ver`.
  // Returns [0, ''] or an error tuple.
  syncRun = async (engine_dir, opt_li = []) => {
    // Without a step flag the run is the plan of everything: nothing is
    // touched before `--init` and `--sync` say so.
    const is_init = optOf(opt_li, OPT_INIT, false),
      is_sync = optOf(opt_li, OPT_SYNC, false),
      is_plan = !is_init && !is_sync,
      is_dry = optOf(opt_li, OPT_IS_DRY, false) || is_plan,
      host_os = hostOs(),
      [os_code, os_li] = targetOsLi(host_os, optOf(opt_li, OPT_OS)),
      remote = optOf(opt_li, OPT_REMOTE, CHROMIUM_GIT),
      ver_path = join(engine_dir, 'chromium.ver'),
      pinned = (await read(ver_path)).trim(),
      tag = optOf(opt_li, OPT_TAG, pinned)
    if (!host_os) return [ERR_OS, process.platform + ' is not a build host']
    if (os_code) return [os_code, os_li]
    if (!VER_RE.test(tag)) return [ERR_VER, tag]
    const src_dir = join(engine_dir, 'src'),
      link_text = LINK_NAME + ' -> ' + LINK_TARGET,
      gclient_path = join(engine_dir, '.gclient'),
      init_li = is_init || is_plan ? await initCmdLi(engine_dir, remote) : [],
      step_li =
        is_sync || is_plan ? stepLi(tag, optOf(opt_li, OPT_IS_HOOK, true)) : [],
      show = ([cmd_li, cwd]) =>
        console.log('(' + cwd + ') $ ' + cmd_li.join(' '))
    if (is_dry) {
      console.log(
        '# ' + relative(ROOT, gclient_path) + '\n' + gclientText(remote, os_li)
      )
      if (init_li.length) {
        console.log('# --init')
        init_li.forEach(show)
      }
      step_li.forEach(([title, cwd, cmd_li], idx) => {
        console.log('[' + (idx + 1) + '/' + step_li.length + '] ' + title)
        cmd_li.forEach((cmd) => show([cmd, cwd]))
      })
      // `git clean` of the third step removes the untracked link.
      if (step_li.length) console.log('(src) link ' + link_text)
      if (is_plan)
        console.log(
          '\nplan only: pass --init --sync to bring the tree to ' + tag
        )
      return [0, '']
    }
    // gclient is never installed behind the back of its user: a real sync
    // starts only with the gclient of the tree or with one on PATH, nothing
    // is written before this check.
    const gclient = gclientFind(engine_dir)
    if (is_sync && !gclient)
      return [
        ERR_NO_GCLIENT,
        'no depot_tools in the tree and none on PATH, see ' + GCLIENT_DOC
      ]
    if (tag !== pinned) await write(ver_path, tag + '\n')
    if (is_init) {
      await mkdir(src_dir, { recursive: true })
      for (const [cmd_li, cwd] of init_li) {
        const [code] = await cmdRun(cmd_li, resolve(engine_dir, cwd), true)
        if (code !== 0) return [ERR_CMD, cmd_li.join(' '), code]
      }
      await write(gclient_path, gclientText(remote, os_li))
      const link_li = await linkEnsure(src_dir)
      if (link_li[0] !== 0) return link_li
      console.log(
        'init: ' + relative(ROOT, gclient_path) + ', link ' + link_text
      )
    }
    if (!is_sync) return [0, '']
    for (const [idx, [title, cwd, cmd_li]] of step_li.entries()) {
      if (cmd_li.length === 0) continue
      console.log('\n[' + (idx + 1) + '/' + step_li.length + '] ' + title)
      for (const cmd of cmd_li) {
        const [code] = await cmdRun(
          cmd[0] === 'gclient' ? [gclient, ...cmd.slice(1)] : cmd,
          resolve(engine_dir, cwd),
          true
        )
        if (code !== 0) return [ERR_CMD, cmd.join(' '), code]
      }
      // Right after the checkout, before anything is downloaded.
      if (idx === 0) {
        const check_li = await tagCheck(src_dir, tag)
        if (check_li[0] !== 0) return check_li
      }
    }
    // `git clean` removed the link, the build graph needs it back.
    const link_li = await linkEnsure(src_dir)
    if (link_li[0] !== 0) return link_li
    console.log(
      '\nChromium tree is checked out at: ' + tag + ', link ' + link_text
    )
    return [0, '']
  }
