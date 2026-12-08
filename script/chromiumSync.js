#!/usr/bin/env -S bun
import { existsSync, lstatSync } from 'node:fs'
import { mkdir, readlink, symlink } from 'node:fs/promises'
import { join, relative, resolve } from 'node:path'
import read from '@1-/read'
import write from '@3-/write'
import cmdRun from '../tool/lib/cmdRun.js'
import { DEPOT_TOOLS, depotFind } from '../tool/lib/depot.js'

const USAGE =
    'usage: ./script/chromiumSync.js [--init] [--sync] [--tag <ver>] [--target-os <os,...>]\n' +
    '                             [--remote <url>] [--nohooks] [--dry-run]',
  ROOT = resolve(import.meta.dirname, '..'),
  ENGINE_DIR = resolve(ROOT, 'engine'),
  // `embed/` becomes //blink_webview of the build graph through this link in
  // the source root: GN cannot mount a directory outside of it.
  LINK_NAME = 'blink_webview',
  LINK_TARGET = '../../embed',
  // The target_os values of gclient, nacl is gone from Chromium.
  OS_LI = ['android', 'chromeos', 'fuchsia', 'ios', 'linux', 'mac', 'win'],
  HOST_OS_MAP = { darwin: 'mac', linux: 'linux', win32: 'win' },
  // A release tag, four numbers: one version names several commits,
  // `refs/tags/<ver>` is the one that was released.
  VER_RE = /^\d+\.\d+\.\d+\.\d+$/,
  // The value of an option of a run. Given twice, the last one wins.
  optOf = (opt_li, key, fallback) =>
    opt_li.findLast(([name]) => name === key)?.[1] ?? fallback,
  // Commands of `--init` for the tree as it is: [command, directory], the
  // directory relative to `engine/`. A checkout keeps its history, only the
  // remote follows `--remote`.
  initCmdLi = async (engine_dir, remote) => {
    const src_dir = join(engine_dir, 'src')
    if (!existsSync(join(src_dir, '.git')))
      return [
        [['git', '-c', 'init.defaultBranch=main', 'init', '--quiet'], 'src'],
        [['git', 'remote', 'add', 'origin', remote], 'src']
      ]
    const [code, url] = await cmdRun(
      ['git', 'remote', 'get-url', 'origin'],
      src_dir
    )
    return code === 0 && url.trim() === remote
      ? []
      : [[['git', 'remote', 'set-url', 'origin', remote], 'src']]
  },
  // Runs a command with its output going straight to the terminal: a sync
  // downloads for a long time and has to show its progress.
  cmdShow = async (cmd_li, cwd) =>
    await Bun.spawn(cmd_li, {
      cwd,
      env: process.env,
      stdin: 'inherit',
      stdout: 'inherit',
      stderr: 'inherit'
    }).exited

// The fork on AtomGit carries the release tags `engine/chromium.ver` names;
// `--remote` points elsewhere, the official source for instance.
export const CHROMIUM_GIT = 'https://atomgit.com/net3/chromium.git',
  GCLIENT_DOC =
    'https://chromium.googlesource.com/chromium/src/+/main/docs/linux/build_instructions.md',
  ERR_ARGS = 1, // unknown option or a missing value
  ERR_OS = 2, // an unknown target_os, or a host that is no build host
  ERR_VER = 3, // the tag is not four numbers
  ERR_NO_GCLIENT = 4, // gclient is not on PATH
  ERR_TAG = 5, // HEAD of the source tree is not the tag
  ERR_CMD = 6, // a git or gclient command failed
  ERR_LINK = 7, // the path of the link is something else
  // Options of a run, given as [OPT_* constant, value].
  OPT_INIT = 1, // create the source tree, the link and .gclient
  OPT_SYNC = 2, // bring the tree to the tag, the dependencies and the hooks
  OPT_TAG = 3, // the release tag, `engine/chromium.ver` by default; it is pinned
  OPT_OS = 4, // extra target_os values of .gclient, comma separated
  OPT_REMOTE = 5, // git remote of the source tree, `--init` applies it
  OPT_IS_HOOK = 6, // false skips `gclient runhooks`
  OPT_IS_DRY = 7, // print `.gclient` and every command, touch nothing
  OPT_KEY_MAP = {
    '--tag': OPT_TAG,
    '--target-os': OPT_OS,
    '--remote': OPT_REMOTE
  },
  // The `target_os` of .gclient: the host and the extra systems, each once.
  // Returns [0, list] or [ERR_OS, name].
  targetOsLi = (host_os, os_text) => {
    const extra_li = (os_text ?? '')
        .split(',')
        .map((os) => os.trim().toLowerCase())
        .filter(Boolean),
      unknown = extra_li.find((os) => !OS_LI.includes(os))
    return unknown
      ? [ERR_OS, unknown]
      : [0, [...new Set([host_os, ...extra_li])]]
  },
  // `engine/.gclient`: the solution is unmanaged because this script moves
  // the HEAD to the tag, gclient only brings dependencies and hooks.
  // `checkout_configuration: "small"` is the slimming switch upstream offers.
  gclientText = (remote, os_li) =>
    [
      'solutions = [',
      '  {',
      '    "name": "src",',
      '    "url": "' + remote + '",',
      '    "managed": False,',
      '    "custom_vars": {',
      '      "checkout_configuration": "small"',
      '    },',
      '  },',
      ']',
      '',
      'target_os = [ ' + os_li.map((os) => '"' + os + '"').join(', ') + ' ]',
      ''
    ].join('\n'),
  // The five steps of a sync: [title, directory, commands].
  //   fetch: one shallow commit of the tag, no history to download.
  //   sync: --no-history and --delete_unversioned_trees keep the tree small,
  //         --reset drops the patches of patch.js, --nohooks defers the hooks.
  //         clang and the sysroots are GCS dependencies of DEPS, they arrive
  //         here whatever --nohooks says.
  //   clean: what sync left behind in the source tree.
  //   hooks: the toolchains. On mac they are mac_toolchain, the lastchange
  //          hooks, vpython3_common, landmines and dsymutil.
  //   bootstrap: the python3 and the cipd tools of the depot_tools the sync
  //          brought, without touching its checkout. Until then `gn`,
  //          `gclient` and `ninja` of the tree stop at a missing bootstrap.
  stepLi = (tag, is_hook) => [
    [
      'fetch the tag',
      'src',
      [
        [
          'git',
          'fetch',
          '--depth=1',
          '--force',
          'origin',
          '+refs/tags/' + tag + ':refs/tags/' + tag
        ],
        ['git', 'checkout', '--detach', '--force', 'refs/tags/' + tag]
      ]
    ],
    [
      'gclient sync',
      '.',
      [
        [
          'gclient',
          'sync',
          '--no-history',
          '--force',
          '--reset',
          '--nohooks',
          '--delete_unversioned_trees'
        ]
      ]
    ],
    ['git clean', 'src', [['git', 'clean', '-ffd']]],
    ['gclient runhooks', '.', is_hook ? [['gclient', 'runhooks']] : []],
    ['bootstrap depot_tools', DEPOT_TOOLS, [['./ensure_bootstrap']]]
  ],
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
  },
  // The gclient of a sync: the one of the source tree once DEPS brought it,
  // before that the one on PATH. Returns '' when there is none.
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
      host_os = HOST_OS_MAP[process.platform] ?? '',
      [os_code, os_li] = targetOsLi(host_os, optOf(opt_li, OPT_OS, '')),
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
        const code = await cmdShow(cmd_li, resolve(engine_dir, cwd))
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
        const code = await cmdShow(
          cmd[0] === 'gclient' ? [gclient, ...cmd.slice(1)] : cmd,
          resolve(engine_dir, cwd)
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

if (import.meta.main) {
  const arg_li = Bun.argv.slice(2)
  if (arg_li.includes('--help') || arg_li.includes('-h')) {
    console.log(USAGE)
    process.exit(0)
  }
  const opt_li = []
  let is_init = false,
    is_sync = false
  for (let idx = 0; idx < arg_li.length; ++idx) {
    const arg = arg_li[idx],
      value = arg_li[idx + 1]
    if (arg === '--init') is_init = true
    else if (arg === '--sync') is_sync = true
    else if (arg === '--dry-run') opt_li.push([OPT_IS_DRY, true])
    else if (arg === '--nohooks') opt_li.push([OPT_IS_HOOK, false])
    // hasOwn keeps inherited keys like `toString` out of the option map.
    else if (Object.hasOwn(OPT_KEY_MAP, arg)) {
      if (value === undefined) {
        console.error('unknown option: ' + arg + ' needs a value\n' + USAGE)
        process.exit(ERR_ARGS)
      }
      ++idx
      opt_li.push([OPT_KEY_MAP[arg], value])
    } else {
      console.error('unknown option: ' + arg + '\n' + USAGE)
      process.exit(ERR_ARGS)
    }
  }
  const [code, out] = await syncRun(ENGINE_DIR, [
    ...opt_li,
    [OPT_INIT, is_init],
    [OPT_SYNC, is_sync]
  ])
  if (code !== 0) {
    console.error('✗ [' + code + '] ' + [].concat(out).join(': '))
    process.exit(code)
  }
}
