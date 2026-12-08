#!/usr/bin/env -S bun
import { join, relative } from 'node:path'
import read from '@1-/read'
import { ISSUE_DIR, ROOT } from './lib/repo.js'
import { cardScan, mdRowLi } from './issueCard.js'
import { FEATURE_LI, IMPLY_LI, PRESET_LI } from '../script/featureTable.js'
import { flagGniText, gniText } from '../script/gnGen.js'

const USAGE = 'usage: ./tool/featureMatrixCheck.js',
  INDEX_MD = join(ISSUE_DIR, 'index.md'),
  FEATURE_MARK_LI = ['<!-- feature:start -->', '<!-- feature:end -->'],
  PRESET_MARK_LI = ['<!-- preset:start -->', '<!-- preset:end -->'],
  FEATURE_HEAD = '| 类别 | 特性 |',
  PRESET_HEAD = '| 预设 | 包含 |',
  ERR_CHECK_FAIL = 1, // exit code once any error was found
  ERR_TABLE_FEATURE = 2, // the feature table and the matrix disagree
  ERR_TABLE_CARD = 3, // the owner cards of the table and the matrix differ
  ERR_CARD_OWNER = 4, // the owner card of a feature does not exist
  ERR_PRESET_MISMATCH = 5, // a preset of the table and the matrix differs
  ERR_PRESET_IOS = 6, // a preset expands into a feature iOS refuses
  ERR_IMPLY = 7, // an implication names an unknown feature or forms a cycle
  ERR_GNI_STALE = 8, // a gni of embed/ is not what the table generates
  // [file, what `bun script/gnGen.js --gni` writes into it]
  GNI_LI = [
    [join(ROOT, 'embed/blink_wv.gni'), gniText],
    [join(ROOT, 'embed/blink_wv_flag.gni'), flagGniText]
  ],
  // Rows of the table between two markers of `issue/index.md`.
  markedRowLi = (md_text, [start, end], head) => {
    const from = md_text.indexOf(start)
    return from < 0
      ? []
      : mdRowLi(md_text.slice(from + start.length, md_text.indexOf(end)), head)
  },
  backtickLi = (cell) => [...cell.matchAll(/`([^`]+)`/g)].map((hit) => hit[1]),
  sameSet = (a_li, b_li) =>
    [...a_li].sort().join('|') === [...b_li].sort().join('|'),
  show = (where) => (where.startsWith('/') ? relative(ROOT, where) : where),
  // The names a preset pulls in, nested members only. The preset table of
  // `issue/index.md` keeps the same nesting, its rows name the preset they
  // build on, sorted alphabetically.
  memberLiOf = (member_map, preset) => {
    const out_set = new Set(),
      walk = (name) => {
        if (out_set.has(name)) return
        out_set.add(name)
        for (const member of member_map.get(name) ?? []) walk(member)
      }
    for (const member of member_map.get(preset) ?? []) walk(member)
    return out_set
  }

// `script/featureTable.js` is the single source of the features. Every
// feature of the table names exactly the features the matrix of index.md
// lists, and the owner cards it lists are the ones the matrix names.
export const tableCheck = (index_md, table_li, card_li) => {
  const err_li = [],
    row_li = markedRowLi(index_md, FEATURE_MARK_LI, FEATURE_HEAD),
    name_li = row_li.flatMap((row) => backtickLi(row[1])),
    owner_map = new Map(
      row_li.flatMap((row) =>
        backtickLi(row[1]).map((feature) => [
          feature,
          row[4].split(',').map((id) => id.trim())
        ])
      )
    ),
    card_set = new Set(card_li.map((card) => card.id)),
    seen_set = new Set()
  if (name_li.length !== new Set(name_li).size)
    err_li.push([
      ERR_TABLE_FEATURE,
      'issue/index.md',
      'a feature is listed twice'
    ])
  for (const { feature, card_li: own_li, is_preset } of table_li) {
    if (is_preset) continue
    if (seen_set.has(feature))
      err_li.push([ERR_TABLE_FEATURE, feature, 'is listed twice in the table'])
    seen_set.add(feature)
    if (!owner_map.has(feature))
      err_li.push([ERR_TABLE_FEATURE, feature, 'is missing from the matrix'])
    if (!sameSet(own_li, owner_map.get(feature) ?? []))
      err_li.push([
        ERR_TABLE_CARD,
        feature,
        'table ' +
          own_li.join(', ') +
          ', matrix ' +
          (owner_map.get(feature) ?? []).join(', ')
      ])
    for (const id of own_li)
      if (!card_set.has(id)) err_li.push([ERR_CARD_OWNER, feature, id])
  }
  for (const feature of owner_map.keys())
    if (!seen_set.has(feature))
      err_li.push([
        ERR_TABLE_FEATURE,
        feature,
        'the matrix names it, the table does not'
      ])
  return err_li
}

// The presets of the table are the three of `issue/index.md`, and each one
// expands into the same member set on both sides, the nesting of the rows
// resolved through the rows themselves.
export const presetCheck = (index_md, preset_li, ios_ban_set) => {
  const err_li = [],
    preset_map = new Map(preset_li),
    row_map = new Map(
      markedRowLi(index_md, PRESET_MARK_LI, PRESET_HEAD).map(([name, cell]) => [
        backtickLi(name)[0],
        backtickLi(cell)
      ])
    ),
    name_set = new Set(preset_li.map(([preset]) => preset))
  for (const [preset] of preset_li) {
    if (!row_map.has(preset)) {
      err_li.push([ERR_PRESET_MISMATCH, preset, 'is missing from the matrix'])
      continue
    }
    const member_set = memberLiOf(preset_map, preset)
    if (!sameSet([...member_set], [...memberLiOf(row_map, preset)]))
      err_li.push([ERR_PRESET_MISMATCH, preset, 'the members differ'])
    for (const member of member_set)
      if (ios_ban_set.has(member))
        err_li.push([ERR_PRESET_IOS, preset, 'expands into ' + member])
  }
  for (const preset of row_map.keys())
    if (!name_set.has(preset))
      err_li.push([
        ERR_PRESET_MISMATCH,
        preset,
        'the matrix names it, the table does not'
      ])
  return err_li
}

// Every implication names features of the table and none of them closes a
// cycle: the expansion of `gnGen.js` would never terminate otherwise.
export const implyCheck = (imply_li, name_set) => {
  const err_li = [],
    edge_map = new Map(imply_li)
  for (const [feature, dep_li] of imply_li) {
    const bad_li = [feature, ...dep_li].filter((name) => !name_set.has(name))
    if (bad_li.length)
      err_li.push([
        ERR_IMPLY,
        feature + ' -> ' + dep_li.join(', '),
        'not a feature: ' + bad_li.join(', ')
      ])
    const seen_set = new Set(),
      walk = (name) => {
        for (const dep of edge_map.get(name) ?? [])
          if (!seen_set.has(dep)) {
            seen_set.add(dep)
            walk(dep)
          }
      }
    walk(feature)
    if (seen_set.has(feature))
      err_li.push([ERR_IMPLY, feature, 'forms a cycle'])
  }
  return err_li
}

// The gni files of embed/ are generated: a hand edit is lost at the next run.
export const gniCheck = (path, gni_text, of) =>
  gni_text === of()
    ? []
    : [ERR_GNI_STALE, path, 'run bun script/gnGen.js --gni']

if (import.meta.main) {
  const arg_li = Bun.argv.slice(2)
  if (arg_li.includes('--help') || arg_li.includes('-h')) {
    console.log(USAGE)
    process.exit(0)
  }
  if (arg_li.length > 0) {
    console.error(USAGE)
    process.exit(ERR_CHECK_FAIL)
  }
  const index_md = await read(INDEX_MD),
    card_li = await cardScan(),
    ios_ban_set = new Set(
      FEATURE_LI.filter((entry) => entry.is_ios_ban).map(
        (entry) => entry.feature
      )
    ),
    // One gniCheck answers with a list, the lists join the errors.
    gni_err_li = (
      await Promise.all(
        GNI_LI.map(async ([path, of]) => gniCheck(path, await read(path), of))
      )
    ).flat(),
    err_li = [
      ...tableCheck(index_md, FEATURE_LI, card_li),
      ...presetCheck(index_md, PRESET_LI, ios_ban_set),
      ...implyCheck(
        IMPLY_LI,
        new Set(FEATURE_LI.map((entry) => entry.feature))
      ),
      ...gni_err_li
    ]
  for (const [code, where, ...data_li] of err_li)
    console.log('✗ [' + code + '] ' + show(where) + ': ' + data_li.join('\n'))
  console.log('feature: errors ' + err_li.length)
  process.exit(err_li.length > 0 ? ERR_CHECK_FAIL : 0)
}
