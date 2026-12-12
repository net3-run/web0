// The records the macros write to `WEB0_META_OUT` (0309): one line a record,
// fields split by tabs. A record is an array whose first place is its kind, so
// an unknown kind of a later SDK passes through untouched.

export const // The place of the kind in every record.
  RECORD_KIND = 0,
  KIND_FN = 0,
  KIND_METHOD = 1,
  KIND_CONST = 2,
  KIND_RESOURCE = 3,
  KIND_STRUCT = 4,
  KIND_FIELD = 5,
  KIND_OTHER = 6,
  // fn: [kind, plugin, rust_name, arg_li, ret, doc, flag_li, js_name]. The
  // plugin names the Rust name, which the record of `#[export]` carries too, so
  // a name alone merges with the signature of the same function.
  FN_PLUGIN = 1,
  FN_RUST_NAME = 2,
  FN_ARG_LI = 3,
  FN_RET = 4,
  FN_DOC = 5,
  FN_FLAG_LI = 6,
  FN_JS_NAME = 7,
  // method: [kind, plugin, type, name, receiver, arg_li, ret, doc, flag_li]
  MT_TYPE = 2,
  MT_NAME = 3,
  MT_RECEIVER = 4,
  MT_ARG_LI = 5,
  MT_RET = 6,
  MT_DOC = 7,
  MT_FLAG_LI = 8,
  // const: [kind, plugin, name, path, doc]
  CO_NAME = 2,
  CO_PATH = 3,
  CO_DOC = 4,
  // resource: [kind, plugin, type, type_name, doc]
  RE_PLUGIN = 1,
  RE_TYPE = 2,
  RE_TYPE_NAME = 3,
  RE_DOC = 4,
  // struct: [kind, plugin, type, doc]
  ST_TYPE = 2,
  ST_DOC = 3,
  // field: [kind, plugin, type, name, js_name, ty, doc]
  FI_TYPE = 2,
  FI_NAME = 3,
  FI_JS_NAME = 4,
  FI_TY = 5,
  FI_DOC = 6,
  // One argument of a signature: [name, type].
  ARG_NAME = 0,
  ARG_TY = 1,
  // The flags of a function: `async`.
  FLAG_ASYNC = 'async'

const // The kind of a record by the name of its line.
  KIND_MAP = {
    fn: KIND_FN,
    method: KIND_METHOD,
    const: KIND_CONST,
    resource: KIND_RESOURCE,
    struct: KIND_STRUCT,
    field: KIND_FIELD
  },
  // The places of `ch` outside a generic, a tuple and a slice: the `>` that
  // ends a return arrow closes nothing.
  sepAtLi = (text, ch) => {
    const out = []
    let depth = 0,
      prev = ''
    for (let idx = 0; idx < text.length; ++idx) {
      const c = text[idx]
      if (depth === 0 && c === ch) out.push(idx)
      if (c === '<' || c === '(' || c === '[') ++depth
      else if (
        (c === '>' || c === ')' || c === ']') &&
        depth > 0 &&
        !(c === '>' && prev === '-')
      )
        --depth
      prev = c
    }
    return out
  }

export const // Splits `text` on the separators that are not inside a generic, a tuple or
  // a slice, and answers the pieces.
  textSplit = (text, ch) => {
    const at_li = sepAtLi(text, ch)
    if (at_li.length === 0) return [text]
    const out = []
    let at = 0
    for (const idx of at_li) {
      out.push(text.slice(at, idx))
      at = idx + 1
    }
    out.push(text.slice(at))
    return out
  },
  // The index of the first such separator, -1 where the text holds none.
  splitAt = (text, ch) => sepAtLi(text, ch)[0] ?? -1

const flagParse = (text) => (text ? text.split(',').filter(Boolean) : []),
  argLiParse = (text) =>
    text
      ? textSplit(text, ',').map((arg) => {
          const at = splitAt(arg, ':')
          return at < 0 ? ['', arg] : [arg.slice(0, at), arg.slice(at + 1)]
        })
      : [],
  fieldOf = (field_li, at) => field_li[at] ?? '',
  // A record of a known kind, as an array; a kind of a later SDK stays a line.
  recordParse = (line) => {
    const field_li = line.split('\t'),
      kind = KIND_MAP[fieldOf(field_li, 0)]
    if (kind === undefined) return [KIND_OTHER, line]
    const plugin = fieldOf(field_li, 1)
    switch (kind) {
      case KIND_FN:
        return [
          KIND_FN,
          plugin,
          fieldOf(field_li, 2),
          argLiParse(fieldOf(field_li, 3)),
          fieldOf(field_li, 4),
          fieldOf(field_li, 5),
          flagParse(fieldOf(field_li, 6)),
          fieldOf(field_li, 7)
        ]
      case KIND_METHOD:
        return [
          KIND_METHOD,
          plugin,
          fieldOf(field_li, 2),
          fieldOf(field_li, 3),
          fieldOf(field_li, 4),
          argLiParse(fieldOf(field_li, 5)),
          fieldOf(field_li, 6),
          fieldOf(field_li, 7),
          flagParse(fieldOf(field_li, 8))
        ]
      case KIND_CONST:
        return [
          KIND_CONST,
          plugin,
          fieldOf(field_li, 2),
          fieldOf(field_li, 3),
          fieldOf(field_li, 4)
        ]
      case KIND_RESOURCE:
        return [
          KIND_RESOURCE,
          plugin,
          fieldOf(field_li, 2),
          fieldOf(field_li, 3),
          fieldOf(field_li, 4)
        ]
      case KIND_STRUCT:
        return [KIND_STRUCT, plugin, fieldOf(field_li, 2), fieldOf(field_li, 3)]
      default:
        return [
          KIND_FIELD,
          plugin,
          fieldOf(field_li, 2),
          fieldOf(field_li, 3),
          fieldOf(field_li, 4),
          fieldOf(field_li, 5),
          fieldOf(field_li, 6)
        ]
    }
  },
  // Removes the exact duplicates of a list of records.
  dedup = (record_li) => {
    const seen = new Set()
    return record_li.filter((record) => {
      const key = JSON.stringify(record)
      if (seen.has(key)) return false
      seen.add(key)
      return true
    })
  },
  // Whether a record has a plugin of its own: the derives know none, and the
  // struct and field records belong to the types the file defines.
  unattributed = (record) =>
    record[RECORD_KIND] !== KIND_OTHER &&
    record[RECORD_KIND] !== KIND_STRUCT &&
    record[RECORD_KIND] !== KIND_FIELD &&
    record[1] === '',
  // Whether a function record names nothing but its name: an empty list of
  // arguments and an empty return type.
  fnNameOnly = (record) =>
    record[FN_ARG_LI].length === 0 && record[FN_RET] === '',
  resourceNameOnly = (record) =>
    record[RE_TYPE_NAME] === '' && record[RE_DOC] === '',
  // Attaches the records of no plugin to the one plugin of the file, or to the
  // plugin whose name-only record names the same Rust name.
  recordAttach = (record_li) => {
    const plugin_li = metaPluginLi(record_li)
    if (plugin_li.length === 1) {
      const only = plugin_li[0]
      return record_li.map((record) =>
        unattributed(record) ? [record[0], only, ...record.slice(2)] : record
      )
    }
    // Several plugins in one file: a record of a path alone names the Rust
    // name, and a complete record of that name is the one to attach. A
    // function renamed in JS keeps the Rust name, so both records meet here.
    const by_name = new Map()
    for (const record of record_li)
      if (
        record[RECORD_KIND] === KIND_FN &&
        record[FN_PLUGIN] !== '' &&
        fnNameOnly(record)
      ) {
        const name = record[FN_RUST_NAME],
          at = by_name.get(name)
        if (at === undefined) by_name.set(name, record[FN_PLUGIN])
        else if (at !== record[FN_PLUGIN]) by_name.set(name, '')
      }
    return record_li.map((record) => {
      if (!unattributed(record)) return record
      const plugin =
        record[RECORD_KIND] === KIND_FN
          ? by_name.get(record[FN_RUST_NAME])
          : ''
      return plugin ? [record[0], plugin, ...record.slice(2)] : record
    })
  },
  // Drops a record of a name alone where the signature of the same name is in
  // the file, and the record of a resource whose full record is.
  mergeNameOnly = (record_li) => {
    const full = new Set()
    for (const record of record_li) {
      if (record[RECORD_KIND] === KIND_FN && !fnNameOnly(record))
        full.add('f' + record[FN_PLUGIN] + '\t' + record[FN_RUST_NAME])
      if (record[RECORD_KIND] === KIND_RESOURCE && !resourceNameOnly(record))
        full.add('r' + record[RE_PLUGIN] + '\t' + record[RE_TYPE])
    }
    return record_li.filter((record) => {
      if (record[RECORD_KIND] === KIND_FN && fnNameOnly(record))
        return !full.has('f' + record[FN_PLUGIN] + '\t' + record[FN_RUST_NAME])
      if (record[RECORD_KIND] === KIND_RESOURCE && resourceNameOnly(record))
        return !full.has('r' + record[RE_PLUGIN] + '\t' + record[RE_TYPE])
      return true
    })
  }

export const // Parses the records of one metadata file. A blank line and a comment are no
  // record, and a line may end the CRLF way.
  metaParse = (text) =>
    text
      .split(/\r?\n/)
      .filter((line) => line !== '' && !line.startsWith('#'))
      .map(recordParse),
  // Merges the records of a build: duplicates out, the signature of a name in
  // place of the name alone, and the records of no plugin attached to theirs.
  metaMerge = (record_li) =>
    dedup(mergeNameOnly(dedup(recordAttach(dedup(record_li))))),
  // The plugins a file names, in the order they appear.
  metaPluginLi = (record_li) => [
    ...new Set(
      record_li
        .filter(
          (record) =>
            record[RECORD_KIND] !== KIND_STRUCT &&
            record[RECORD_KIND] !== KIND_FIELD &&
            record[RECORD_KIND] !== KIND_OTHER &&
            record[1] !== ''
        )
        .map((record) => record[1])
    )
  ],
  // The records of one plugin, with the types the file defines kept for the
  // JSDoc of any plugin that names them.
  metaPlugin = (record_li, plugin) =>
    record_li.filter(
      (record) =>
        record[RECORD_KIND] === KIND_STRUCT ||
        record[RECORD_KIND] === KIND_FIELD ||
        record[1] === plugin
    )
