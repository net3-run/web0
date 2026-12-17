// The DEPS of a gclient tree as data, and the prefetch plan that brings
// every pinned revision over a link that drops long transfers: one small
// shallow fetch per repository, and a batched fetch of bare blobs for the
// repositories whose packs still do not cross. `syncFetch.js` runs the plan,
// `syncGcs.py` installs the GCS objects.

export const depsParse = (text, name, parent_eff = {}) => {
    // `parent_eff` holds the effective vars of the parents of gclient. A
    // var answers from the parents first, from this file after: when
    // gclient recurses into a DEPS file, the vars of the root shadow the
    // ones of the file, `build_with_chromium` of devtools-frontend among
    // them. The Python a DEPS file uses: assignments whose values are
    // strings, numbers, booleans, None, lists, tuples, dicts and the calls
    // Var(), Str() and Condition(). Comments, trailing commas and adjacent
    // string literals included, everything else a parse error on purpose: a
    // new construct goes here, it is never guessed at.
    let pos = 0
    const fail = (what) => {
        throw new Error(
          what +
            ', line ' +
            text.slice(0, pos).split('\n').length +
            ' of ' +
            name
        )
      },
      skip = () => {
        for (;;) {
          const ch = text[pos]
          if (ch === '#') while (pos < text.length && text[pos] !== '\n') ++pos
          else if (ch === ' ' || ch === '\t' || ch === '\n' || ch === '\r')
            ++pos
          else return
        }
      },
      eat = (ch) => {
        skip()
        if (text[pos] !== ch) fail('a ' + JSON.stringify(ch) + ' is expected')
        ++pos
      },
      word = () => {
        skip()
        const found = /^[A-Za-z_][A-Za-z0-9_]*/.exec(text.slice(pos))
        if (!found) fail('a name is expected')
        pos += found[0].length
        return found[0]
      },
      // One quoted literal, the common escapes only.
      literal = () => {
        const quote = text[pos]
        if (quote !== "'" && quote !== '"') fail('a string is expected')
        ++pos
        let out = ''
        for (;;) {
          if (pos >= text.length) fail('a string never ends')
          const ch = text[pos++]
          if (ch === quote) return out
          if (ch === '\\') {
            const esc = {
                n: '\n',
                t: '\t',
                r: '\r',
                '\\': '\\',
                "'": "'",
                '"': '"'
              }[text[pos]],
              after = text[pos]
            if (esc === undefined)
              fail('the escape \\' + after + ' is not supported')
            out += esc
            ++pos
            continue
          }
          out += ch
        }
      },
      // The vars of this file. A var answers from the parents of gclient
      // first and from the vars dict of this file after.
      own = {},
      varOf = (var_name) => {
        if (var_name in parent_eff) return parent_eff[var_name]
        if (own.vars && var_name in own.vars) return own.vars[var_name]
        fail('Var(' + var_name + ') is defined nowhere')
      },
      // After an item of a dict, a list or a call: the next one or the end.
      sepOrEnd = (close) => {
        skip()
        if (text[pos] === ',') {
          ++pos
          skip()
          return
        }
        if (text[pos] !== close) fail('a , or a ' + close + ' is expected')
      },
      primary = () => {
        skip()
        const ch = text[pos]
        if (ch === "'" || ch === '"') {
          let out = literal()
          // Adjacent literals concatenate, comments between them included.
          skip()
          while (text[pos] === "'" || text[pos] === '"') {
            out += literal()
            skip()
          }
          return out
        }
        if (ch === '{') {
          const map = {}
          ++pos
          skip()
          while (text[pos] !== '}') {
            const key = value()
            eat(':')
            if (key in map)
              fail(
                'the key ' + JSON.stringify(key) + ' of the dict is given twice'
              )
            map[key] = value()
            sepOrEnd('}')
          }
          ++pos
          return map
        }
        if (ch === '[') {
          const item_li = []
          ++pos
          skip()
          while (text[pos] !== ']') {
            item_li.push(value())
            sepOrEnd(']')
          }
          ++pos
          return item_li
        }
        if (ch === '(') {
          ++pos
          const item_li = [value()]
          let tuple = false
          skip()
          while (text[pos] === ',') {
            tuple = true
            ++pos
            skip()
            if (text[pos] === ')') break
            item_li.push(value())
            sepOrEnd(')')
          }
          eat(')')
          // One item without a comma is a group, not a tuple.
          return tuple ? item_li : item_li[0]
        }
        if (/[0-9]/.test(ch)) {
          const found = /^\d+(\.\d+)?/.exec(text.slice(pos))
          pos += found[0].length
          return found[1] ? parseFloat(found[0]) : parseInt(found[0])
        }
        const what = word()
        if (what === 'True') return true
        if (what === 'False') return false
        if (what === 'None') return null
        eat('(')
        const arg_li = []
        skip()
        while (text[pos] !== ')') {
          arg_li.push(value())
          sepOrEnd(')')
        }
        ++pos
        if (what === 'Var') return varOf(arg_li[0])
        if (what === 'Str') {
          if (arg_li.length !== 1 || typeof arg_li[0] !== 'string')
            fail('Str takes one string')
          return arg_li[0]
        }
        // gclient knows Str and Var only (gclient_eval.py), everything
        // else a loud end.
        fail(what + ' is not a call a DEPS file may use')
      },
      // A value may be a chain of `+`: urls assembled from Var()s and
      // literals, the one binary operator a DEPS file uses.
      value = () => {
        let out = primary()
        for (;;) {
          skip()
          if (text[pos] !== '+') return out
          ++pos
          out = out + primary()
        }
      }
    // The assignments a sync reads are vars, deps and recursedeps; the rest
    // parse and go to gclient.
    for (;;) {
      skip()
      if (pos >= text.length) break
      const key = word()
      eat('=')
      if (key in own) fail(key + ' is assigned twice')
      own[key] = value()
    }
    // The effective vars of this scope, what the questions of the
    // conditions answer with; a `{name}` in a value names one of them, as
    // gclient expands it with the rules of str.format: `{{` is a literal
    // brace, and the `${{platform}}` of the cipd package names stays
    // `${platform}`.
    const vars_eff = { ...own.vars, ...parent_eff },
      expand = (text2) => {
        // What the rules of str.format leave unconsumed (`{}`, `{0}`,
        // `{a.b}`, `{x:>10}`, a lone `{`) is where the formatter of gclient
        // raises; the `${{platform}}` of the cipd names survives as
        // `${platform}`.
        const rest = text2.replace(/\{\{|\}\}|\{[A-Za-z_][A-Za-z0-9_]*\}/g, '')
        if (/[{}]/.test(rest))
          fail('a brace in ' + JSON.stringify(text2) + ' is not a {name} var')
        return text2.replace(
          /\{\{|\}\}|\{([A-Za-z_][A-Za-z0-9_]*)\}/g,
          (all, var_name) => {
            if (var_name === undefined) return all === '{{' ? '{' : '}'
            if (!(var_name in vars_eff))
              fail('{' + var_name + '} is defined nowhere')
            return String(vars_eff[var_name])
          }
        )
      },
      expandObj = (val) => {
        if (val === null || typeof val !== 'object') return val
        if (Array.isArray(val))
          return val.map((item) =>
            typeof item === 'string' ? expand(item) : expandObj(item)
          )
        return Object.fromEntries(
          Object.entries(val).map(([field, field_val]) => [
            field,
            typeof field_val === 'string'
              ? expand(field_val)
              : expandObj(field_val)
          ])
        )
      },
      // With use_relative_paths the names of the deps are relative to the
      // directory of their own DEPS file, without it they start at src/.
      use_rel = own.use_relative_paths === true,
      deps = {}
    for (const [raw_key, raw_val] of Object.entries(own.deps ?? {})) {
      const key = expand(raw_key)
      if (!key.startsWith('src/') && !use_rel)
        fail(key + ' is not under src/ and use_relative_paths is not set')
      const val = Array.isArray(raw_val) ? raw_val[0] : raw_val
      deps[key] = typeof val === 'string' ? expand(val) : expandObj(val)
    }
    const recurse_li = (own.recursedeps ?? []).map((entry) => {
      if (!Array.isArray(entry)) return entry
      // The second item of a tuple names the DEPS file of the recursion.
      if (entry.length > 1 && entry[1] !== 'DEPS')
        fail(
          'the DEPS file of ' +
            entry[0] +
            ' is ' +
            JSON.stringify(entry[1]) +
            ', only DEPS is supported'
        )
      return entry[0]
    })
    return [vars_eff, deps, recurse_li, use_rel]
  },
  // The path of a dependency under the source root. A name of `src/...`
  // names it from there, unless the DEPS file said use_relative_paths: then
  // every name joins the directory of the file, `src/` in it included, the
  // way the _postprocess_deps of gclient joins it.
  depPath = (dep_name, base_rel, use_rel = false) =>
    use_rel || !dep_name.startsWith('src/')
      ? base_rel
        ? base_rel + '/' + dep_name
        : dep_name
      : dep_name.slice(4),
  // [path, url, revision, condition] of the git dependencies pinned by a
  // full sha. A name with `%` names one side of an os switch, not a
  // directory; a revision that is not a full sha stays to gclient, it goes
  // out with a line of its own.
  gitLi = (deps, base_rel, use_rel = false) => {
    const row_li = []
    for (const [dep_name, val] of Object.entries(deps)) {
      if (dep_name.includes('%')) continue
      const url =
        typeof val === 'string'
          ? val
          : val !== null && typeof val === 'object'
            ? val.url
            : ''
      if (typeof url !== 'string' || !url.includes('@')) continue
      const at = url.lastIndexOf('@'),
        rev = url.slice(at + 1)
      if (!/^[0-9a-f]{40}$/.test(rev)) {
        console.log(
          depPath(dep_name, base_rel, use_rel) +
            ': pinned to ' +
            rev +
            ', gclient brings it'
        )
        continue
      }
      row_li.push([
        depPath(dep_name, base_rel, use_rel),
        url.slice(0, at),
        rev,
        val !== null &&
        typeof val === 'object' &&
        typeof val.condition === 'string'
          ? val.condition
          : null
      ])
    }
    return row_li
  },
  // [path, bucket, object, sha256sum, size_bytes, condition, output_file]
  // of the gcs dependencies, the conditions of the entry and of the object
  // merged the way gclient merges them.
  gcsLi = (deps, base_rel, use_rel = false) => {
    const row_li = []
    for (const [dep_name, val] of Object.entries(deps)) {
      if (val === null || typeof val !== 'object' || val.dep_type !== 'gcs')
        continue
      const cond = typeof val.condition === 'string' ? val.condition : ''
      for (const obj of val.objects ?? []) {
        const obj_cond = typeof obj.condition === 'string' ? obj.condition : ''
        row_li.push([
          depPath(dep_name, base_rel, use_rel),
          val.bucket,
          obj.object_name,
          obj.sha256sum,
          obj.size_bytes,
          cond && obj_cond
            ? '(' + cond + ') and (' + obj_cond + ')'
            : cond || obj_cond,
          obj.output_file ?? ''
        ])
      }
    }
    return row_li
  },
  // [path, condition] of the cipd dependencies, the packages `--skip-cipd`
  // leaves to the next sync without it.
  cipdLi = (deps, base_rel, use_rel = false) => {
    const row_li = []
    for (const [dep_name, val] of Object.entries(deps))
      if (val !== null && typeof val === 'object' && val.dep_type === 'cipd')
        row_li.push([
          depPath(dep_name, base_rel, use_rel),
          typeof val.condition === 'string' ? val.condition : ''
        ])
    return row_li
  }

export const NET_GIT_OPT = [
    '-c',
    'http.lowSpeedLimit=2000',
    '-c',
    'http.lowSpeedTime=45',
    '-c',
    'http.version=HTTP/1.1'
  ],
  // The blobs a batch asks for; a batch that fails halves until it crosses.
  BLOB_BATCH = 64,
  // The promisor remote a batched fetch configures for its own lifetime.
  PROMISOR = 'pcbatch',
  DEP_PATH = 0,
  DEP_URL = 1,
  DEP_REV = 2,
  GCS_PATH = 0,
  GCS_BUCKET = 1,
  GCS_OBJECT = 2,
  GCS_SHA = 3,
  GCS_SIZE = 4,
  GCS_COND = 5,
  GCS_FILE = 6,
  DEP_COND = 3,
  // The shallow fetch of one pinned revision. HEAD goes in as a have:
  // gclient's checkouts carry no ref at all, and without a have the server
  // sends the whole history.
  plainFetchCmd = (url, rev) => [
    'git',
    ...NET_GIT_OPT,
    'fetch',
    '--no-tags',
    '--depth=1',
    '--negotiation-include=HEAD',
    url,
    rev
  ],
  // The four promisor settings, set before a batched fetch and gone after.
  promisorSetLi = (url) => [
    ['git', 'config', 'remote.' + PROMISOR + '.url', url],
    ['git', 'config', 'remote.' + PROMISOR + '.promisor', 'true'],
    [
      'git',
      'config',
      'remote.' + PROMISOR + '.partialclonefilter',
      'blob:none'
    ],
    ['git', 'config', 'extensions.partialClone', PROMISOR]
  ],
  promisorRmLi = () =>
    [
      'remote.' + PROMISOR + '.url',
      'remote.' + PROMISOR + '.promisor',
      'remote.' + PROMISOR + '.partialclonefilter',
      'extensions.partialClone'
    ].map((key) => ['git', 'config', '--unset-all', key]),
  // The commits and the trees of a revision, no blobs yet.
  treesFetchCmd = (rev) => [
    'git',
    ...NET_GIT_OPT,
    'fetch',
    '--no-tags',
    '--depth=1',
    '--filter=blob:none',
    '--negotiation-include=HEAD',
    PROMISOR,
    rev
  ],
  // The blobs the revision has and HEAD has not, `?`-marked by the listing.
  missingBlobCmd = (rev) => [
    'git',
    'rev-list',
    '--objects',
    '--missing=print',
    '--no-object-names',
    rev,
    '--not',
    'HEAD'
  ],
  // One batch of bare oids on stdin: a line of stdin is a refspec and a
  // bare oid wants one object, and noop negotiation sends no have.
  blobsFetchCmd = () => [
    'git',
    '-c',
    'fetch.negotiationAlgorithm=noop',
    ...NET_GIT_OPT,
    'fetch',
    PROMISOR,
    '--no-tags',
    '--no-write-fetch-head',
    '--recurse-submodules=no',
    '--filter=blob:none',
    '--stdin'
  ],
  blobBatchLi = (oid_li) => {
    const batch_li = []
    for (let idx = 0; idx < oid_li.length; idx += BLOB_BATCH)
      batch_li.push(oid_li.slice(idx, idx + BLOB_BATCH))
    return batch_li
  },
  // The public read url of a GCS object, what the resumable download takes.
  gcsUrl = (bucket, object_name) =>
    'https://storage.googleapis.com/' + bucket + '/' + object_name,
  // A resumable download of one object: a stalled link gives up after 45s
  // the way the git calls do, the whole download after 30 minutes.
  curlCmd = (url, file) => [
    'curl',
    '-sS',
    '-L',
    '-C',
    '-',
    '--speed-limit',
    '2000',
    '--speed-time',
    '45',
    '-m',
    '1800',
    '-o',
    file,
    url
  ]
