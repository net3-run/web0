import { existsSync, statSync } from 'node:fs'
import { mkdir } from 'node:fs/promises'
import { dirname, join } from 'node:path'
import { tmpdir } from 'node:os'
import read from '@1-/read'
import cmdRun from '../../lib/cmd.js'
import {
  BLOB_BATCH,
  DEP_COND,
  DEP_PATH,
  DEP_REV,
  GCS_BUCKET,
  GCS_OBJECT,
  GCS_SIZE,
  blobsFetchCmd,
  cipdLi,
  curlCmd,
  depsParse,
  depPath,
  gitLi,
  gcsLi,
  gcsUrl,
  missingBlobCmd,
  plainFetchCmd,
  blobBatchLi,
  promisorRmLi,
  promisorSetLi,
  treesFetchCmd
} from './syncDeps.js'

// The prefetch of the pinned revisions: a walk of the DEPS of the tree and
// the fetches that bring every pinned revision and GCS object over a link
// that drops long transfers. `syncDeps.js` plans the commands, this file
// runs them; `syncGcs.py` answers the conditions and installs the GCS
// objects.

export const // The attempts alternate: the odd ones go through the proxy of the
  // environment, the even ones go direct. The proxy stays in the
  // environment, no git config ever learns it.
  PROXY_KEY_LI = [
    'HTTPS_PROXY',
    'HTTP_PROXY',
    'https_proxy',
    'http_proxy',
    'ALL_PROXY',
    'all_proxy'
  ],
  NO_PROXY = 'localhost,127.0.0.1',
  NET_TRIES = 4, // the attempts of one network call
  PLAIN_TRIES = 2, // the whole pack gives up sooner, the batches follow
  DL_TRIES = 30, // a resumable download keeps what arrived and tries again
  RETRY_WAIT_MS = 3000,
  // The download directory outside the repository, asked for at call time
  // so a run follows the TMPDIR of its own moment. It stays between runs:
  // a half-fetched object resumes where it stopped.
  dlDir = () => join(tmpdir(), 'web0-gcs'),
  PY_SCRIPT = join(import.meta.dirname, 'syncGcs.py'),
  // The plan reads the conditions and the markers, the rows go in on stdin
  // and the answer comes out on stdout; nothing lands on a disk before a
  // download really starts.
  gcsPlanCmd = (py, engine_dir) => [py, '-BsE', PY_SCRIPT, 'plan', engine_dir],
  gcsCondCmd = (py, engine_dir) => [py, '-BsE', PY_SCRIPT, 'cond', engine_dir],
  gcsInstallCmd = (py, engine_dir, dl_dir) => [
    py,
    '-BsE',
    PY_SCRIPT,
    'install',
    engine_dir,
    dl_dir
  ]

let net_count = 0

export const // One throw of the proxy question: the odd attempts take the proxy of
  // the environment when there is one, the even ones go direct. A question
  // of the object store never wakes the lazy fetch of git either.
  netEnv = () => {
    const with_proxy =
        ++net_count % 2 === 1 && PROXY_KEY_LI.some((key) => process.env[key]),
      env = {
        ...process.env,
        GIT_NO_LAZY_FETCH: '1',
        NO_PROXY: NO_PROXY,
        no_proxy: NO_PROXY
      }
    if (!with_proxy) for (const key of PROXY_KEY_LI) delete env[key]
    return [env, with_proxy]
  },
  // One network call: retried, the proxy and the direct route alternating.
  // Returns '' or the last error line.
  netRun = async (cmd_li, cwd, stdin = '', tries = NET_TRIES) => {
    let last = 'no output'
    for (let try_num = 1; try_num <= tries; ++try_num) {
      const [env, with_proxy] = netEnv()
      console.log(
        '  try ' +
          try_num +
          ' of ' +
          tries +
          (with_proxy ? ' (proxy)' : ' (direct)')
      )
      const proc = Bun.spawn(cmd_li, {
        cwd,
        env,
        stdin: 'pipe',
        stdout: 'pipe',
        stderr: 'pipe'
      })
      proc.stdin.write(stdin)
      proc.stdin.end()
      const [out, err, code] = await Promise.all([
        new Response(proc.stdout).text(),
        new Response(proc.stderr).text(),
        proc.exited
      ])
      if (code === 0) return ''
      last = err.trim().split('\n').pop().slice(0, 200)
      console.log('  failed: ' + last)
      if (try_num < tries)
        await Bun.sleep(Math.min(RETRY_WAIT_MS * try_num, 20000))
    }
    return last
  },
  // One local call with something on its stdin, the output captured.
  // Returns [exit_code, output].
  cmdRunStdin = async (cmd_li, cwd, stdin) => {
    const proc = Bun.spawn(cmd_li, {
      cwd,
      env: process.env,
      stdin: 'pipe',
      stdout: 'pipe',
      stderr: 'pipe'
    })
    proc.stdin.write(stdin)
    proc.stdin.end()
    const [out, err, code] = await Promise.all([
      new Response(proc.stdout).text(),
      new Response(proc.stderr).text(),
      proc.exited
    ])
    return [code, out + err]
  },
  lazyOff = () => ({ ...process.env, GIT_NO_LAZY_FETCH: '1' }),
  // The python for the questions of conditions: the one of the tree's
  // depot_tools first, the one on PATH after. Returns [py, depot_ok]; the
  // answers need gclient_eval out of the depot_tools of the tree.
  pyFind = (engine_dir) => {
    const depot_dir = join(engine_dir, 'src', 'third_party', 'depot_tools'),
      py = existsSync(join(depot_dir, 'python-bin', 'python3'))
        ? join(depot_dir, 'python-bin', 'python3')
        : Bun.which('python3')
    return [py, py && existsSync(join(depot_dir, 'gclient_eval.py'))]
  },
  // Whether the checkout has the revision. With the lazy fetch off, a
  // question of a missing object never turns into a whole history.
  hasRev = async (repo_dir, rev) =>
    (
      await cmdRun(
        ['git', 'cat-file', '-e', rev + '^{commit}'],
        repo_dir,
        false,
        lazyOff()
      )
    )[0] === 0,
  // The objects the revision has and HEAD has not, the `?` lines of the
  // listing.
  missingBlobs = async (repo_dir, rev) => {
    const [code, out] = await cmdRun(
      missingBlobCmd(rev),
      repo_dir,
      false,
      lazyOff()
    )
    return code === 0
      ? out
          .split('\n')
          .filter((line) => line.startsWith('?'))
          .map((line) => line.slice(1))
      : []
  },
  // One batch, a failure cuts it in halves. A line of stdin is a refspec,
  // and a bare oid is a refspec that wants one object. `run` is the network
  // call, '' or the last error line.
  pull = async (repo_dir, batch, run = netRun) => {
    if (batch.length === 0) return true
    if ((await run(blobsFetchCmd(), repo_dir, batch.join('\n') + '\n')) === '')
      return true
    if (batch.length === 1) {
      console.log('  blob ' + batch[0] + ' never arrived')
      return false
    }
    const mid = Math.floor(batch.length / 2)
    return (
      (await pull(repo_dir, batch.slice(0, mid), run)) &&
      (await pull(repo_dir, batch.slice(mid), run))
    )
  },
  // The commits and the trees first, then the missing blobs in batches. The
  // promisor remote lives for the fetch and its settings are gone after.
  batched = async (repo_dir, url, rev, run = netRun) => {
    let ok = true
    for (const cmd_li of promisorSetLi(url)) {
      const [code] = await cmdRun(cmd_li, repo_dir)
      if (code !== 0) return false
    }
    if (!(await hasRev(repo_dir, rev))) {
      ok =
        (await run(treesFetchCmd(rev), repo_dir)) === '' &&
        (await hasRev(repo_dir, rev))
    }
    if (ok) {
      const oid_li = await missingBlobs(repo_dir, rev),
        batch_li = blobBatchLi(oid_li)
      console.log(
        '  ' + oid_li.length + ' blobs in ' + batch_li.length + ' batches'
      )
      for (const [idx, batch] of batch_li.entries()) {
        if (!(await pull(repo_dir, batch, run))) {
          ok = false
          break
        }
        console.log(
          '  ' +
            Math.min((idx + 1) * BLOB_BATCH, oid_li.length) +
            '/' +
            oid_li.length
        )
      }
    }
    for (const cmd_li of promisorRmLi()) await cmdRun(cmd_li, repo_dir)
    return ok && (await missingBlobs(repo_dir, rev)).length === 0
  },
  // Brings one pinned revision to its checkout; a dry run only says how it
  // would. Returns '' or the failure line.
  revEnsure = async (src_dir, rel, url, rev, is_dry, run = netRun) => {
    const repo_dir = join(src_dir, rel),
      show = (cmd_li) => console.log('(' + rel + ') $ ' + cmd_li.join(' '))
    if (!existsSync(join(repo_dir, '.git'))) {
      console.log(rel + ': not checked out, gclient brings it')
      return ''
    }
    const here = await hasRev(repo_dir, rev),
      short_li = here ? await missingBlobs(repo_dir, rev) : []
    if (here && short_li.length === 0) {
      console.log(rel + ': ' + rev.slice(0, 10) + ' is here')
      return ''
    }
    console.log(
      rel +
        ': ' +
        (here ? short_li.length + ' blobs short of ' : 'missing ') +
        rev.slice(0, 10)
    )
    show(plainFetchCmd(url, rev))
    if (is_dry) {
      console.log('(' + rel + ') a pack that still fails goes in batches:')
      promisorSetLi(url).forEach(show)
      show(treesFetchCmd(rev))
      show(blobsFetchCmd())
      console.log(
        '  ' + BLOB_BATCH + ' bare oids a batch on stdin, a failed batch halves'
      )
      promisorRmLi().forEach(show)
      return ''
    }
    let ok
    if (here) {
      // The commit is here and only its blobs are short: the batches ask
      // for exactly those.
      ok = await batched(repo_dir, url, rev, run)
    } else {
      ok =
        (await run(plainFetchCmd(url, rev), repo_dir, '', PLAIN_TRIES)) ===
          '' && (await hasRev(repo_dir, rev))
      if (!ok) ok = await batched(repo_dir, url, rev, run)
    }
    return ok ? '' : rel + ' stayed short of ' + rev
  },
  // A resumable download: curl -C - until the file is the size the DEPS
  // promised, the proxy and the direct route alternating.
  dlResume = async (url, file, size) => {
    await mkdir(dirname(file), { recursive: true })
    for (let try_num = 1; try_num <= DL_TRIES; ++try_num) {
      const [env, with_proxy] = netEnv()
      console.log(
        '  try ' +
          try_num +
          ' of ' +
          DL_TRIES +
          (with_proxy ? ' (proxy)' : ' (direct)')
      )
      await cmdRun(curlCmd(url, file), dirname(file), true, env)
      const have = statSync(file, { throwIfNoEntry: false })?.size ?? 0
      if (have === size) return true
      console.log('  ' + have + '/' + size + ' bytes this time')
      if (try_num < DL_TRIES)
        await Bun.sleep(Math.min(RETRY_WAIT_MS * try_num, 20000))
    }
    return false
  },
  // The git rows a level keeps: the ones whose condition holds, the ones
  // without a condition, every row when no python can answer. Returns
  // [kept_li, dropped_li]; a dropped row would send the prefetch after a
  // version gclient itself never brings.
  rowsInCondition = async (engine_dir, row_li, vars_eff) => {
    const cond_li = row_li.map((row) => row[DEP_COND]).filter(Boolean)
    if (cond_li.length === 0) return [row_li, []]
    const [py, depot_ok] = pyFind(engine_dir)
    if (!py || !depot_ok) return [row_li, []]
    const [code, out] = await cmdRunStdin(
      gcsCondCmd(py, engine_dir),
      engine_dir,
      JSON.stringify({ vars: vars_eff, cond_li })
    )
    if (code !== 0) {
      console.log(
        'conditions unasked, gclient answers them: ' +
          out.trim().split('\n').pop()
      )
      return [row_li, []]
    }
    // The answer aligns with the conditional rows alone, so the rows walk
    // with a counter of their own: an unconditional row ahead of a
    // conditional one would put every answer one row off.
    const keep = JSON.parse(out.split('\n')[0]),
      kept_li = [],
      dropped_li = []
    let cond_idx = 0
    for (const row of row_li) {
      if (!row[DEP_COND]) kept_li.push(row)
      else (keep[cond_idx++] ? kept_li : dropped_li).push(row)
    }
    return [kept_li, dropped_li]
  },
  // The GCS objects: what this host still misses, resumed downloads, then
  // the install through the code of gclient itself. Returns [kind, ''] or
  // [kind, message].
  gcsEnsure = async (engine_dir, scope_li, is_dry, is_skip_cipd) => {
    if (scope_li.every(([, gcs_rows]) => gcs_rows.length === 0))
      return [PF_OK, '']
    const [py, depot_ok] = pyFind(engine_dir)
    if (!py || !depot_ok) {
      console.log(
        'gcs: no depot_tools for the conditions, gclient brings the objects itself'
      )
      return [PF_OK, '']
    }
    const [plan_code, plan_out] = await cmdRunStdin(
      gcsPlanCmd(py, engine_dir),
      engine_dir,
      JSON.stringify({ scopes: scope_li })
    )
    if (plan_code !== 0)
      return [
        PF_CMD,
        'the gcs plan failed: ' + plan_out.trim().split('\n').pop()
      ]
    const { needed, cipd } = JSON.parse(plan_out.split('\n')[0])
    if (is_skip_cipd && cipd.length > 0)
      console.log('cipd skipped: ' + [...new Set(cipd)].sort().join(', '))
    if (needed.length === 0) {
      console.log('gcs: every object for this host is in place')
      return [PF_OK, '']
    }
    const bytes = needed.reduce((sum, row) => sum + row[GCS_SIZE], 0),
      dl_dir = dlDir()
    console.log('gcs: ' + needed.length + ' objects short, ' + bytes + ' bytes')
    for (const row of needed) {
      const file = join(dl_dir, row[GCS_OBJECT]),
        url = gcsUrl(row[GCS_BUCKET], row[GCS_OBJECT])
      console.log('(dl) $ ' + curlCmd(url, file).join(' '))
      if (is_dry) continue
      if (!(await dlResume(url, file, row[GCS_SIZE])))
        return [
          PF_CMD,
          'the download of ' + row[GCS_OBJECT] + ' never finished'
        ]
    }
    const install_cmd = gcsInstallCmd(py, engine_dir, dl_dir)
    console.log('(engine) $ ' + install_cmd.join(' '))
    if (is_dry) return [PF_OK, '']
    const [code, out] = await cmdRunStdin(
      install_cmd,
      engine_dir,
      JSON.stringify(needed)
    )
    if (code === 0) return [PF_OK, '']
    console.log(out)
    return [PF_CMD, 'the gcs install failed: ' + out.trim().split('\n').pop()]
  }

export const PF_OK = 0, // the plan ran, or the prefetch finished
  PF_DEPS = 1, // a DEPS file did not parse
  PF_CMD = 2, // a fetch, a download or an install failed
  // The walk of the DEPS of the tree and its fetches; a dry run prints the
  // plan and touches nothing but its questions of the checkouts. `run` is
  // the network call, '' or the last error line. Returns [kind, ''] or
  // [kind, message].
  prefetchRun = async (
    src_dir,
    engine_dir,
    is_dry,
    is_skip_cipd,
    run = netRun
  ) => {
    console.log('\n== prefetch ==')
    const deps_path = join(src_dir, 'DEPS')
    if (!existsSync(deps_path)) {
      console.log('no DEPS at src yet, gclient brings the tree on its own')
      return [PF_OK, '']
    }
    const scope_li = [],
      // One DEPS file: its revisions brought, then the DEPS of the
      // recursedeps among them, out of the revision just brought. The
      // effective vars of the file go to its scopes and to the files it
      // recurses into: gclient answers the vars of a root over the ones of
      // a file it recursed into.
      walk = async (show_from, base_rel, parent_eff, label) => {
        let text
        if (show_from === null) text = await read(deps_path)
        else {
          const [code, out] = await cmdRun(
            ['git', 'show', show_from[1] + ':DEPS'],
            show_from[0],
            false,
            lazyOff()
          )
          if (code !== 0)
            return [
              PF_CMD,
              'the DEPS of ' +
                label +
                ' never showed: ' +
                out.trim().split('\n').pop()
            ]
          text = out
        }
        let parsed
        try {
          parsed = depsParse(text, label, parent_eff)
        } catch (err) {
          return [PF_DEPS, err.message]
        }
        const [vars_eff, deps, recurse_li, use_rel] = parsed,
          row_li = gitLi(deps, base_rel, use_rel)
        scope_li.push([
          vars_eff,
          gcsLi(deps, base_rel, use_rel),
          cipdLi(deps, base_rel, use_rel)
        ])
        const [kept_li, dropped_li] = await rowsInCondition(
          engine_dir,
          row_li,
          vars_eff
        )
        dropped_li.forEach((row) =>
          console.log(
            row[DEP_PATH] + ': out of its condition, gclient leaves it'
          )
        )
        for (const [rel, url, rev] of kept_li) {
          const bad = await revEnsure(src_dir, rel, url, rev, is_dry, run)
          if (bad) return [PF_CMD, bad]
        }
        const row_map = new Map(kept_li.map((row) => [row[DEP_PATH], row]))
        for (const entry of recurse_li) {
          const row = row_map.get(
            depPath(Array.isArray(entry) ? entry[0] : entry, base_rel, use_rel)
          )
          if (row === undefined) continue
          const repo_dir = join(src_dir, row[DEP_PATH])
          if (!(await hasRev(repo_dir, row[DEP_REV]))) {
            console.log(
              row[DEP_PATH] +
                ': skipped, its revision ' +
                row[DEP_REV].slice(0, 10) +
                ' is not here'
            )
            continue
          }
          const [kind, bad] = await walk(
            [repo_dir, row[DEP_REV]],
            row[DEP_PATH],
            vars_eff,
            row[DEP_PATH] + '/DEPS'
          )
          if (kind !== PF_OK) return [kind, bad]
        }
        return [PF_OK, '']
      }
    const [kind, bad] = await walk(null, '', {}, 'DEPS')
    if (kind !== PF_OK) return [kind, bad]
    return gcsEnsure(engine_dir, scope_li, is_dry, is_skip_cipd)
  }
