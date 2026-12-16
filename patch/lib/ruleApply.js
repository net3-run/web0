// Applying one rule to the text of its file. Everything here is pure: the
// engine reads a file once, threads its text through the rules of that file
// and writes the result only after every rule passed.

import sha from '../../lib/sha.js'

const // Every hit of an anchor, a literal string or a regex, global or not.
  hitLi = (text, anchor) => {
    if (typeof anchor === 'string') {
      const out_li = []
      for (
        let at = text.indexOf(anchor);
        at >= 0;
        at = text.indexOf(anchor, at + anchor.length)
      )
        out_li.push({ index: at, length: anchor.length })
      return out_li
    }
    const re = anchor.global
      ? anchor
      : new RegExp(anchor.source, anchor.flags + 'g')
    return [...text.matchAll(re)].map((hit) => ({
      index: hit.index,
      length: hit[0].length
    }))
  },
  // GN wraps in `if () {}` with the body moved two spaces in, C++ in `#if`.
  isGn = (file) => /\.gni?$/.test(file),
  guardLi = (file, guard) =>
    isGn(file) ? ['if (' + guard + ') {', '}'] : ['#if ' + guard, '#endif'],
  // The whole lines of a hit: a guard wraps statements, never a fragment.
  lineSpan = (text, hit) => {
    const from = text.lastIndexOf('\n', hit.index - 1) + 1,
      // The search starts at the last character: a hit that ends with a
      // newline ends its own line there.
      end = text.indexOf('\n', hit.index + hit.length - 1),
      to = end < 0 ? text.length : end + 1
    return { index: from, length: to - from }
  },
  // What takes the place of one hit.
  hitPatch = (text, rule, span) => {
    const { op } = rule,
      body = text.slice(span.index, span.index + span.length)
    if (op === OP_REPLACE) return rule.with
    if (op === OP_INSERT_BEFORE) return rule.with + body
    if (op === OP_INSERT_AFTER) return body + rule.with
    if (op !== OP_WRAP_GUARD) return ''
    const [open, close] = guardLi(rule.file, rule.guard),
      indent = body.match(/^[ \t]*/)[0],
      // The last line may be the end of a file without a newline.
      tail = body.endsWith('\n') ? '' : '\n'
    return isGn(rule.file)
      ? indent +
          open +
          '\n' +
          body
            .split('\n')
            .map((line) => line && '  ' + line)
            .join('\n') +
          tail +
          indent +
          close +
          '\n'
      : indent + open + '\n' + body + tail + indent + close + '\n'
  },
  // Applies a rule to every hit, the last hit first so the indexes of the
  // hits before it stay valid.
  rulePatch = (text, rule, hit_li) => {
    let out = text
    for (let idx = hit_li.length - 1; idx >= 0; --idx) {
      const span =
        rule.op === OP_WRAP_GUARD ? lineSpan(out, hit_li[idx]) : hit_li[idx]
      out =
        out.slice(0, span.index) +
        hitPatch(out, rule, span) +
        out.slice(span.index + span.length)
    }
    return out
  },
  // Whether the effect of a rule is already at a hit. An insert or a guard
  // leaves its anchor in place, so the check looks next to the hit; a replace
  // or a remove consumes the anchor and can leave nothing here.
  isMarked = (text, rule, hit) => {
    const { op } = rule
    if (op === OP_INSERT_BEFORE)
      return (
        hit.index >= rule.with.length &&
        text.startsWith(rule.with, hit.index - rule.with.length)
      )
    if (op === OP_INSERT_AFTER)
      return text.startsWith(rule.with, hit.index + hit.length)
    if (op !== OP_WRAP_GUARD) return false
    const [open, close] = guardLi(rule.file, rule.guard),
      line_start = text.lastIndexOf('\n', hit.index - 1) + 1
    if (line_start === 0) return false
    const prev_start = text.lastIndexOf('\n', line_start - 2) + 1,
      // A hit on the last line without a newline has no line after it and
      // so no close line: the guard cannot be here.
      hit_nl = text.indexOf('\n', hit.index + hit.length - 1)
    if (hit_nl < 0) return false
    const close_start = hit_nl + 1,
      close_end = text.indexOf('\n', close_start)
    return (
      text.slice(prev_start, line_start - 1).trim() === open &&
      text.slice(close_start, close_end < 0 ? undefined : close_end).trim() ===
        close
    )
  },
  // Whether the text a rule left behind is in the file while its anchor is
  // gone: the tree was patched, then the source moved on.
  traceIn = (text, rule, is_patched) =>
    // A remove leaves nothing behind, so it goes by git: a file that differs
    // from HEAD carries patches, a clean one never saw the rule.
    rule.op === OP_REMOVE
      ? is_patched
      : (rule.op === OP_WRAP_GUARD &&
          text.includes(guardLi(rule.file, rule.guard)[0])) ||
        (rule.op === OP_REPLACE && text.includes(rule.with))

export const OP_REPLACE = 1, // `with` replaces the hit
  OP_INSERT_BEFORE = 2, // `with` goes in front of the hit, the hit stays
  OP_INSERT_AFTER = 3, // `with` goes behind the hit, the hit stays
  OP_WRAP_GUARD = 4, // the lines of the hit go inside `if (guard)` or `#if guard`
  OP_REMOVE = 5, // the hit is deleted
  OP_ADD = 6, // `embed/patch/<from>` becomes a new `file`
  OP_REMOVE_FILE = 7, // the whole file is deleted
  OP_LI = [
    OP_REPLACE,
    OP_INSERT_BEFORE,
    OP_INSERT_AFTER,
    OP_WRAP_GUARD,
    OP_REMOVE,
    OP_ADD,
    OP_REMOVE_FILE
  ],
  // State of a rule in a source tree.
  ST_NONE = 0, // unapplied: the anchor is there and the patch is not
  ST_DONE = 1, // applied
  ST_DRIFT = 2, // neither: the source moved under the anchor
  ERR_DRIFT = 3, // the exit code once a rule drifted
  // One rule against the current text of its file, given its record of the
  // last run and whether git sees the file as patched. An unapplied rule
  // returns the text with itself applied, so the next rule of the file can
  // anchor on it. `before_sha` is the fingerprint of the text it judged, the
  // record of the rule before the patch.
  ruleState = (text, rule, record, is_patched) => {
    const fp = sha(text),
      state = (code, out_text, out_hit_li) => ({
        state: code,
        text: out_text,
        hit_li: out_hit_li,
        before_sha: fp
      })
    if (record?.after === fp) return state(ST_DONE, text, [])
    const hit_li = hitLi(text, rule.anchor),
      patch = () => state(ST_NONE, rulePatch(text, rule, hit_li), hit_li)
    // The file is exactly what this rule saw before it was applied, whatever
    // a similar line next to the anchor looks like.
    if (record?.before === fp)
      return hit_li.length === (rule.expect ?? 1)
        ? patch()
        : state(ST_DRIFT, text, hit_li)
    const mark_li = hit_li.map((hit) => isMarked(text, rule, hit))
    if (mark_li.length > 0 && mark_li.every(Boolean))
      return state(ST_DONE, text, [])
    if (hit_li.length === 0 && traceIn(text, rule, is_patched))
      return state(ST_DONE, text, [])
    if (mark_li.some(Boolean)) return state(ST_DRIFT, text, hit_li)
    return hit_li.length === (rule.expect ?? 1)
      ? patch()
      : state(ST_DRIFT, text, hit_li)
  }
