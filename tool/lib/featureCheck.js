import { join } from 'node:path'
import read from '@1-/read'
import reach from '../../lib/graph.js'
import { backtickLi, mdMarkRowLi, sameLi } from '../../lib/md.js'
import { GEN_LI } from '../../script/lib/gnArg.js'

// `script/lib/featureTable.js` against `issue/index.md`, against the cards
// and against the generated files: the feature matrix, the presets, the
// implications and what the table generates agree, or the check says where.

const FEATURE_MARK_LI = ['<!-- feature:start -->', '<!-- feature:end -->'],
  PRESET_MARK_LI = ['<!-- preset:start -->', '<!-- preset:end -->'],
  FEATURE_HEAD = '| 类别 | 特性 |',
  PRESET_HEAD = '| 预设 | 包含 |'

export const ERR_TABLE_FEATURE = 2, // the feature table and the matrix disagree
  ERR_TABLE_CARD = 3, // the owner cards of the table and the matrix differ
  ERR_CARD_OWNER = 4, // the owner card of a feature does not exist
  ERR_PRESET_MISMATCH = 5, // a preset of the table and the matrix differs
  ERR_PRESET_IOS = 6, // a preset expands into a feature iOS refuses
  ERR_IMPLY = 7, // an implication names an unknown feature or forms a cycle
  ERR_GEN_STALE = 8, // a generated file is not what the table generates
  ERR_PRESET_MEMBER = 9, // a preset member is not in the table
  // Every feature of the table is in the matrix of `index_md` once, and
  // the owner cards it lists are the ones the matrix names.
  tableCheck = (index_md, table_li, card_li) => {
    const err_li = [],
      row_li = mdMarkRowLi(index_md, FEATURE_MARK_LI, FEATURE_HEAD),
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
        err_li.push([
          ERR_TABLE_FEATURE,
          feature,
          'is listed twice in the table'
        ])
      seen_set.add(feature)
      if (!owner_map.has(feature))
        err_li.push([ERR_TABLE_FEATURE, feature, 'is missing from the matrix'])
      if (!sameLi(own_li, owner_map.get(feature) ?? []))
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
  },
  // The presets of the table are the three of `index_md`, and each one
  // expands into the same member set on both sides: the nesting of the rows
  // resolved through the rows themselves, the implications closed. Every
  // member is a feature or a preset of the table, no preset is named twice,
  // and none of the members expands into a feature iOS refuses.
  presetCheck = (index_md, preset_li, imply_li, ios_ban_set, name_set) => {
    const err_li = [],
      pull_map = new Map([...preset_li, ...imply_li]),
      row_map = new Map(
        mdMarkRowLi(index_md, PRESET_MARK_LI, PRESET_HEAD).map(
          ([name, cell]) => [backtickLi(name)[0], backtickLi(cell)]
        )
      ),
      preset_name_set = new Set(preset_li.map(([preset]) => preset)),
      seen_preset_set = new Set()
    for (const [preset, member_li] of preset_li) {
      if (seen_preset_set.has(preset))
        err_li.push([
          ERR_PRESET_MISMATCH,
          preset,
          'is listed twice in the table'
        ])
      seen_preset_set.add(preset)
      // A member that is neither a feature nor a preset of the table is a
      // typo the matrix could copy.
      for (const member of member_li)
        if (!name_set.has(member))
          err_li.push([
            ERR_PRESET_MEMBER,
            preset,
            member + ' is not in the table'
          ])
      if (!row_map.has(preset)) {
        err_li.push([ERR_PRESET_MISMATCH, preset, 'is missing from the matrix'])
        continue
      }
      const member_set = reach(member_li, pull_map)
      if (!sameLi([...member_set], [...reach(row_map.get(preset), pull_map)]))
        err_li.push([ERR_PRESET_MISMATCH, preset, 'the members differ'])
      for (const member of member_set)
        if (ios_ban_set.has(member))
          err_li.push([ERR_PRESET_IOS, preset, 'expands into ' + member])
    }
    for (const preset of row_map.keys())
      if (!preset_name_set.has(preset))
        err_li.push([
          ERR_PRESET_MISMATCH,
          preset,
          'the matrix names it, the table does not'
        ])
    return err_li
  },
  // Every implication names features of the table, never a preset: the
  // expansion of a build walks preset members and implications in one map,
  // an implication on a preset name would shadow the members. No feature is
  // named twice, the second entry would silently win. None of them closes a
  // cycle: the expansion would never terminate otherwise.
  implyCheck = (imply_li, name_set, preset_set) => {
    const err_li = [],
      edge_map = new Map(imply_li),
      key_set = new Set()
    for (const [feature, dep_li] of imply_li) {
      const bad_li = [feature, ...dep_li].filter((name) => !name_set.has(name))
      if (bad_li.length)
        err_li.push([
          ERR_IMPLY,
          feature + ' -> ' + dep_li.join(', '),
          'not a feature: ' + bad_li.join(', ')
        ])
      if (key_set.has(feature))
        err_li.push([ERR_IMPLY, feature, 'is named twice'])
      key_set.add(feature)
      const preset_hit_li = [feature, ...dep_li].filter((name) =>
        preset_set.has(name)
      )
      if (preset_hit_li.length)
        err_li.push([
          ERR_IMPLY,
          feature,
          'names the preset ' + preset_hit_li.join(', ')
        ])
      if (reach(dep_li, edge_map).has(feature))
        err_li.push([ERR_IMPLY, feature, 'forms a cycle'])
    }
    return err_li
  },
  // The files of `GEN_LI` come out of the table: a hand edit is lost at
  // the next run. `text` is what a file holds, `of` what it should hold.
  // The result is a list of error tuples, as every check here returns.
  genCheck = (path, text, of) =>
    text === of()
      ? []
      : [[ERR_GEN_STALE, path, 'run bun script/gnGen.js --gen']],
  // Every generated file against what the table generates now. A file the
  // tree does not have is stale too, and the report names it the same way.
  genCheckLi = async () =>
    (
      await Promise.all(
        GEN_LI.map(async ([path, of]) => {
          let text = ''
          try {
            text = await read(path)
          } catch (err) {
            // Read as empty: stale, like a hand edit.
          }
          return genCheck(path, text, of)
        })
      )
    ).flat()

// The upstream GN arguments of the table, checked against the source tree: a
// name no `BUILD.gn` or `.gni` reads is a setting that changes nothing. The
// `web0_*` arguments stay out of it: `embed/BUILD.gn` reads those, not
// upstream, and the table keeps them out of `arg_li`.

const FILE_GLOB = '**/{BUILD.gn,*.gni}',
  READ_CHUNK = 256, // files read at once
  // The features with arguments, one entry each: an implication may name a
  // feature the table has already listed.
  argEntryLi = (feature_li, link_li) => {
    const entry_map = new Map()
    for (const entry of [...feature_li, ...link_li])
      if (entry.arg_li && !entry_map.has(entry.feature))
        entry_map.set(entry.feature, entry)
    return [...entry_map.values()]
  }

export const ERR_ARG_UNREAD = 5, // an argument no upstream build file reads
  // The names of the upstream arguments the table writes.
  argNameLi = (feature_li, link_li) => [
    ...new Set(
      argEntryLi(feature_li, link_li).flatMap((entry) =>
        entry.arg_li.map((arg) => arg.name)
      )
    )
  ],
  // Which of `name_li` a `BUILD.gn` or a `.gni` of `src_dir` reads, as whole
  // words: every file is read once and the names go in one regex.
  argReadSet = async (src_dir, name_li) => {
    const read_set = new Set()
    if (name_li.length === 0) return read_set
    const name_re = new RegExp('\\b(?:' + name_li.join('|') + ')\\b', 'g'),
      glob = new Bun.Glob(FILE_GLOB),
      path_li = []
    for await (const rel of glob.scan({ cwd: src_dir, onlyFiles: true }))
      path_li.push(rel)
    for (let idx = 0; idx < path_li.length; idx += READ_CHUNK) {
      const text_li = await Promise.all(
        path_li
          .slice(idx, idx + READ_CHUNK)
          .map((rel) => Bun.file(join(src_dir, rel)).text())
      )
      for (const text of text_li)
        for (const hit of text.matchAll(name_re)) read_set.add(hit[0])
    }
    return read_set
  },
  // The features with an argument `read_set` does not cover, each with the
  // names nothing reads.
  argUnreadLi = (feature_li, link_li, read_set) =>
    argEntryLi(feature_li, link_li)
      .map((entry) => [
        entry.feature,
        entry.arg_li
          .map((arg) => arg.name)
          .filter((name) => !read_set.has(name))
      ])
      .filter(([, name_li]) => name_li.length > 0),
  // The warning lines of an unread result.
  argWarnLi = (unread_li) =>
    unread_li.map(
      ([feature, name_li]) =>
        '! arg never read upstream: ' + feature + ': ' + name_li.join(', ')
    )
