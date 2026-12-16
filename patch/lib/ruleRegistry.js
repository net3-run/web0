import { join, resolve } from 'node:path'
import {
  OP_ADD,
  OP_INSERT_AFTER,
  OP_INSERT_BEFORE,
  OP_LI,
  OP_REMOVE_FILE,
  OP_REPLACE,
  OP_WRAP_GUARD
} from './ruleApply.js'

// Patch modules in the order their rules apply; a module exports `rule_li`.
// Rules of one file anchor on the result of the rules before them.

// The rule modules of `patch/rule/`, in the order their rules apply. Every
// file of the directory is listed, `patch.test.js` pins the two equal.
export const MODULE_LI = [
  'rule/buildMount.js',
  'rule/contentGn.js',
  'rule/iosBlink.js',
  'rule/singleProcess.js',
  'rule/v8InitHook.js'
]

const ID_RE = /^[a-z][a-z0-9_]*$/,
  // A build file leaves the tree only when the rule says `force: true`.
  KEEP_EXT_RE = /\.(gni?|grd|grdp|isolate|pydeps)$/,
  ANCHOR_OP_SET = new Set(
    OP_LI.filter((op) => op !== OP_ADD && op !== OP_REMOVE_FILE)
  ),
  WITH_OP_SET = new Set([OP_REPLACE, OP_INSERT_BEFORE, OP_INSERT_AFTER]),
  isInside = (path) =>
    typeof path === 'string' &&
    path.length > 0 &&
    !path.startsWith('/') &&
    !path.split('/').includes('..'),
  isAnchor = (anchor) =>
    typeof anchor === 'string' ? anchor.length > 0 : anchor instanceof RegExp

export const ERR_RULE = 2, // a rule is malformed
  ruleCheck = (rule_li) => {
    const err_li = [],
      id_set = new Set(),
      // An add owns the base content of its file, so it must come before
      // any other rule on that file.
      file_set = new Set()
    rule_li.forEach((rule, idx) => {
      const { id, file, op } = rule,
        bad = (reason) => err_li.push([ERR_RULE, id ?? '#' + idx, reason])
      if (typeof id !== 'string' || !ID_RE.test(id))
        bad('id must be snake_case')
      else if (id_set.has(id)) bad('duplicate id')
      else id_set.add(id)
      if (!isInside(file)) bad('file must be a path inside the source tree')
      if (!OP_LI.includes(op)) return bad('unknown op ' + op)
      if (ANCHOR_OP_SET.has(op)) {
        if (!isAnchor(rule.anchor))
          return bad('anchor must be a non-empty string or a regex')
        if (
          rule.expect !== undefined &&
          !(Number.isInteger(rule.expect) && rule.expect > 0)
        )
          bad('expect must be a positive integer')
      }
      if (WITH_OP_SET.has(op) && typeof rule.with !== 'string')
        bad('op needs `with` text')
      if (op === OP_WRAP_GUARD && typeof rule.guard !== 'string')
        bad('op needs `guard` text')
      if (op === OP_ADD && file_set.has(file))
        bad('add must be the first rule of its file')
      if (op === OP_ADD && rule.from !== undefined && !isInside(rule.from))
        bad('from must be a path inside embed/patch')
      if (
        op === OP_REMOVE_FILE &&
        KEEP_EXT_RE.test(file) &&
        rule.force !== true
      )
        bad('refuses a build file, set force: true to remove it')
      file_set.add(file)
    })
    return err_li
  },
  // Absolute paths of the listed modules plus the ones given on the command
  // line, which a new module is developed against before it is listed.
  moduleLi = (extra_li = []) => [
    ...MODULE_LI.map((path) => join(import.meta.dirname, '..', path)),
    ...extra_li.map((path) => resolve(path))
  ],
  // Loads every module, returns [rule_li, error tuples].
  ruleLi = async (path_li) => {
    const rule_li = (
      await Promise.all(path_li.map((path) => import(path)))
    ).flatMap((mod) => mod.rule_li)
    return [rule_li, ruleCheck(rule_li)]
  }
