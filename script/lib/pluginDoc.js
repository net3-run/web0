// The JSDoc of a plugin: the type a Rust type crosses as, and the text of the
// pure JavaScript stub `web0.<plugin>.js` (0309).

import {
  ARG_NAME,
  ARG_TY,
  CO_DOC,
  CO_NAME,
  FI_DOC,
  FI_JS_NAME,
  FI_TYPE,
  FI_TY,
  FLAG_ASYNC,
  FN_ARG_LI,
  FN_DOC,
  FN_FLAG_LI,
  FN_NAME,
  FN_RET,
  KIND_CONST,
  KIND_FIELD,
  KIND_FN,
  KIND_METHOD,
  KIND_RESOURCE,
  KIND_STRUCT,
  MT_ARG_LI,
  MT_DOC,
  MT_FLAG_LI,
  MT_NAME,
  MT_RET,
  MT_TYPE,
  RECORD_KIND,
  RE_DOC,
  RE_TYPE,
  ST_DOC,
  ST_TYPE,
  textSplit
} from './pluginMeta.js'

export const // The scalar widths and their JS type.
  NUMBER_LI = [
    'i8',
    'i16',
    'i32',
    'isize',
    'u8',
    'u16',
    'u32',
    'usize',
    'f32',
    'f64'
  ],
  BIG_LI = ['i64', 'u64', 'i128', 'u128'],
  BUF_LI = ['Buf', 'MutBuf', 'OwnedBuf', 'PinnedBuf'],
  HANDLE_LI = ['Own', 'Take', 'Ref', 'RefMut', 'Js', 'WeakJs'],
  // The type split into its head and the arguments of its generic, where it
  // has one.
  tySplit = (text) => {
    let at = -1,
      depth = 0
    for (let idx = 0; idx < text.length; ++idx) {
      const c = text[idx]
      if (c === '<') {
        if (depth === 0) {
          at = idx
          break
        }
        ++depth
      } else if (c === '(' || c === '[') ++depth
      else if ((c === '>' || c === ')' || c === ']') && depth > 0) --depth
    }
    if (at < 0) return [text, []]
    const inner = text.slice(at + 1, text.endsWith('>') ? -1 : undefined)
    return [text.slice(0, at), textSplit(inner, ',')]
  },
  // The last segment of a path: `std::vec::Vec` is `Vec`.
  tyName = (text) => {
    const ty = text.trim(),
      at = ty.lastIndexOf('::')
    return at < 0 ? ty : ty.slice(at + 2)
  },
  // A type that may be a union, as the element of an array.
  arrayOf = (text) => (text.includes('|') ? '(' + text + ')[]' : text + '[]'),
  // The JS type a Rust type crosses as.
  tyJs = (text) => {
    let ty = text.trim()
    if (ty === '') return '*'
    // A borrow of a value is the value: only the bytes of a `str` are a
    // string of JS.
    while (ty.startsWith('&')) {
      ty = ty.slice(1)
      if (ty.startsWith("'")) {
        const at = ty.indexOf(' ')
        if (at >= 0) ty = ty.slice(at + 1)
        else if (ty.startsWith("'static")) ty = ty.slice(7)
        else if (ty.startsWith("'_")) ty = ty.slice(2)
        else ty = ty.slice(2)
      }
      if (ty.startsWith('mut ')) ty = ty.slice(4)
      // A line without the space of `mut`: the type starts in upper case or
      // with a borrow or a tuple.
      else if (ty.startsWith('mut') && /^[A-Z&(]/.test(ty.slice(3)))
        ty = ty.slice(3)
      ty = ty.trim()
    }
    if (ty === 'str') return 'string'
    if (ty === '()') return 'void'
    if (ty.startsWith('(') && ty.endsWith(')')) {
      const arg_li = textSplit(ty.slice(1, -1), ',').filter(Boolean)
      return arg_li.length === 0
        ? 'void'
        : '[' + arg_li.map(tyJs).join(', ') + ']'
    }
    const [head, arg_li] = tySplit(ty),
      name = tyName(head),
      // A lifetime is no type argument: `Ref<'_, T>` is `Ref<T>`.
      ty_arg_li = arg_li.filter((arg) => !arg.startsWith("'")),
      inner = ty_arg_li.length === 0 ? '' : ty_arg_li[0]
    if (NUMBER_LI.includes(name)) return 'number'
    if (BIG_LI.includes(name)) return 'number|bigint'
    if (BUF_LI.includes(name)) return 'Uint8Array'
    switch (name) {
      case 'bool':
        return 'boolean'
      case 'String':
        return 'string'
      case 'Value':
      case 'Env':
        return '*'
      case 'JsFunction':
        return 'Function'
      case 'Vec':
        return inner === '' ? '*' : arrayOf(tyJs(inner))
      case 'Option': {
        if (inner === '') return 'undefined'
        const value = tyJs(inner)
        return value.includes('|')
          ? '(' + value + ')|undefined'
          : value + '|undefined'
      }
      case 'Rest':
      case 'Result':
      case 'Box':
        return inner === '' ? '*' : tyJs(inner)
      default:
        return HANDLE_LI.includes(name) && inner !== '' ? tyJs(inner) : name
    }
  },
  // Whether the last parameter takes the arguments the signature does not
  // name.
  restCheck = (ty) => {
    const [head, arg_li] = tySplit(ty)
    return (
      tyName(head) === 'Rest' ||
      (tyName(head) === 'Vec' &&
        arg_li.length === 1 &&
        tyName(arg_li[0]) === 'Value')
    )
  },
  // A doc comment of one line: a closing comment inside it cannot end the
  // block early.
  docEscape = (text) => text.replaceAll('*/', '*\\/'),
  // The `/** ... */` block of the lines given.
  blockText = (line_li) =>
    '/**\n' +
    line_li.map((line) => ' *' + (line === '' ? '' : ' ' + line)).join('\n') +
    '\n */',
  // The argument list of a function, with the rest of the arguments last.
  argText = (arg_li) => {
    const last = arg_li.length - 1
    return arg_li
      .map((arg, at) =>
        at === last && restCheck(arg[ARG_TY])
          ? '...' + arg[ARG_NAME]
          : arg[ARG_NAME]
      )
      .join(', ')
  },
  // The tags of the arguments of a function or a method.
  paramLine = (arg_li) => {
    const last = arg_li.length - 1
    return arg_li.map((arg, at) => {
      const ty = tyJs(arg[ARG_TY])
      return at === last && restCheck(arg[ARG_TY])
        ? '@param {...' + ty + '} ' + arg[ARG_NAME]
        : '@param {' + ty + '} ' + arg[ARG_NAME]
    })
  },
  // The tags of the value a function or a method answers with.
  retLine = (ret, flag_li) => {
    if (ret === '') return []
    const async = flag_li.includes(FLAG_ASYNC)
    if (ret === '()') return async ? ['@returns {Promise<void>}'] : []
    const ty = tyJs(ret)
    return ['@returns {' + (async ? 'Promise<' + ty + '>' : ty) + '}']
  },
  // The signature of a method inside the `@typedef` of its resource.
  methodTypeText = (ret, flag_li, arg_li) => {
    const ret_ty = ret === '' ? 'void' : tyJs(ret)
    return (
      'function(' +
      arg_li.map((arg) => tyJs(arg[ARG_TY])).join(', ') +
      '): ' +
      (flag_li.includes(FLAG_ASYNC) ? 'Promise<' + ret_ty + '>' : ret_ty)
    )
  },
  // The stub of one function.
  fnText = (record) => {
    const arg_li = record[FN_ARG_LI],
      flag_li = record[FN_FLAG_LI],
      doc = record[FN_DOC],
      name = record[FN_NAME],
      name_only = arg_li.length === 0 && record[FN_RET] === '',
      line_li = [
        ...(doc ? [docEscape(doc)] : []),
        ...(name_only
          ? ['@param {...*} arg_li', '@returns {*}']
          : [...paramLine(arg_li), ...retLine(record[FN_RET], flag_li)])
      ],
      async = flag_li.includes(FLAG_ASYNC)
    return (
      blockText(line_li) +
      '\n' +
      'export ' +
      (async ? 'async ' : '') +
      'function ' +
      name +
      '(' +
      (name_only ? '...arg_li' : argText(arg_li)) +
      ') {}'
    )
  },
  // The stub of one constant: its value is not known at build time.
  constText = (record) =>
    blockText([
      ...(record[CO_DOC] ? [docEscape(record[CO_DOC])] : []),
      '@type {number}'
    ]) +
    '\nexport const ' +
    record[CO_NAME] +
    ' = 0;',
  // The `@typedef` of a resource with the methods of its type.
  resourceText = (record, method_li) => {
    const type = record[RE_TYPE]
    return blockText([
      ...(record[RE_DOC] ? [docEscape(record[RE_DOC])] : []),
      '@typedef {Object} ' + type,
      ...method_li.map(
        (method) =>
          '@property {' +
          methodTypeText(
            method[MT_RET],
            method[MT_FLAG_LI],
            method[MT_ARG_LI]
          ) +
          '} ' +
          method[MT_NAME] +
          (method[MT_DOC] ? ' - ' + docEscape(method[MT_DOC]) : '')
      )
    ])
  },
  // The `@typedef` of a struct that crosses as an object.
  structText = (record, field_li) =>
    blockText([
      ...(record[ST_DOC] ? [docEscape(record[ST_DOC])] : []),
      '@typedef {Object} ' + record[ST_TYPE],
      ...field_li.map(
        (field) =>
          '@property {' +
          tyJs(field[FI_TY]) +
          '} ' +
          field[FI_JS_NAME] +
          (field[FI_DOC] ? ' - ' + docEscape(field[FI_DOC]) : '')
      )
    ])

export const // The text of `web0.<plugin>.js`: every function, constant, resource and
  // struct of the records of the plugin.
  docText = (record_li, plugin, module) => {
    const fn_li = [],
      const_li = [],
      method_li = [],
      resource_li = [],
      struct_li = [],
      field_li = []
    for (const record of record_li)
      switch (record[RECORD_KIND]) {
        case KIND_FN:
          if (record[FN_NAME]) fn_li.push(record)
          break
        case KIND_CONST:
          const_li.push(record)
          break
        case KIND_METHOD:
          method_li.push(record)
          break
        case KIND_RESOURCE:
          resource_li.push(record)
          break
        case KIND_STRUCT:
          struct_li.push(record)
          break
        case KIND_FIELD:
          field_li.push(record)
          break
      }
    const header = blockText([
      'The module `web0:' + module + '` of the plugin `' + plugin + '`.',
      '',
      'Generated by script/pluginBuild.js from the records of the build: an',
      'edit here is lost. The module is the dynamic library of the plugin, not',
      'this file; import it as `web0:' + module + '`.',
      ...(const_li.length === 0
        ? []
        : ['', 'The values of the constants are not known at build time.'])
    ])
    const part_li = [
      ...struct_li.map((record) =>
        structText(
          record,
          field_li.filter((field) => field[FI_TYPE] === record[ST_TYPE])
        )
      ),
      ...resource_li.map((record) =>
        resourceText(
          record,
          method_li.filter((method) => method[MT_TYPE] === record[RE_TYPE])
        )
      ),
      ...fn_li.map(fnText),
      ...const_li.map(constText)
    ]
    return [header, ...part_li].join('\n\n') + '\n'
  }
