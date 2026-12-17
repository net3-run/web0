import { DEPOT_TOOLS } from '../../lib/depot.js'

// The plan of a sync as pure functions: what goes into `engine/.gclient`
// and the five steps that bring the tree to the tag. `syncRun.js` runs
// them, with the prefetch of the pinned revisions between the first and
// the second step, planned by `syncDeps.js` and run by `syncFetch.js`.

const // The `target_os` values of gclient, nacl is gone from Chromium.
  OS_LI = ['android', 'chromeos', 'fuchsia', 'ios', 'linux', 'mac', 'win']

export const ERR_OS = 2, // an unknown target_os, or a host that is no build host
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
  // `engine/.gclient`: the solution is unmanaged because the sync moves the
  // HEAD to the tag, gclient only brings dependencies and hooks.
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
  // The five steps of a sync: [title, directory, commands]. The fetch takes
  // `remote`, a URL or the name of a remote the tree already has; it stays
  // origin unless the run names another source for the tag.
  //   fetch: one shallow commit of the tag, no history to download.
  //   sync: --no-history and --delete_unversioned_trees keep the tree small,
  //         --reset drops the patches of patch.js, --nohooks defers the hooks.
  //         clang and the sysroots are GCS dependencies of DEPS, they arrive
  //         here whatever --nohooks says. `skip_cipd` leaves the cipd
  //         packages out, none of them is a build input of web0.
  //   clean: what sync left behind in the source tree.
  //   hooks: the toolchains. On mac they are mac_toolchain, the lastchange
  //          hooks, vpython3_common, landmines and dsymutil.
  //   bootstrap: the python3 and the cipd tools of the depot_tools the sync
  //          brought, without touching its checkout. Until then `gn`,
  //          `gclient` and `ninja` of the tree stop at a missing bootstrap.
  stepLi = (tag, is_hook, remote = 'origin', skip_cipd = false) => [
    [
      'fetch the tag',
      'src',
      [
        [
          'git',
          'fetch',
          '--depth=1',
          '--force',
          remote,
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
          '--delete_unversioned_trees',
          ...(skip_cipd ? ['--ignore-dep-type', 'cipd'] : [])
        ]
      ]
    ],
    ['git clean', 'src', [['git', 'clean', '-ffd']]],
    ['gclient runhooks', '.', is_hook ? [['gclient', 'runhooks']] : []],
    ['bootstrap depot_tools', DEPOT_TOOLS, [['./ensure_bootstrap']]]
  ]
