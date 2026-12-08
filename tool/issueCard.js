import { existsSync } from 'node:fs'
import { readdir } from 'node:fs/promises'
import { join } from 'node:path'
import read from '@1-/read'
import { ISSUE_DIR } from './lib/repo.js'

const README = 'README.md',
  MD_EXT = '.md',
  // A card file is `PPMM_topic.md` and lives in `<state>/<PP_topic>/`.
  ID_RE = /^(\d{4})_/,
  PHASE_DIR_RE = /^\d{2}_/,
  TITLE_RE = /^# (.+)$/,
  KEY_RE = /^([\u4e00-\u9fff]+):/,
  SECTION_RE = /^## (.+)$/,
  DEP_RE = /\b(\d{4})\b/g,
  valueOf = (line_li, key) =>
    line_li
      .find((line) => line.startsWith(key + ':'))
      ?.slice(key.length + 1)
      .trim() ?? ''

// The five sections of a card, in order, and the three header fields.
export const SECTION_LI = [
    '一、闭环目标',
    '二、核心设计与规范要求',
    '三、测试',
    '四、相对参考路径',
    '五、验收标准与执行命令'
  ],
  HEAD_KEY_LI = ['目标包', '目标文件', '前置依赖'],
  // A card moves todo -> ing -> done -> reviewed.
  ISSUE_STATE_LI = ['todo', 'ing', 'done', 'reviewed'],
  idOf = (name) => name.match(ID_RE)?.[1] ?? '',
  // `| a | [t](./x.md) | c |` -> ['a', './x.md', 'c']: a link target
  // replaces its cell so a row can be followed to what it names.
  mdRowLi = (md_text, head) => {
    const line_li = md_text.split('\n'),
      start = line_li.findIndex((line) => line.startsWith(head)),
      row_li = []
    if (start < 0) return row_li
    for (let idx = start + 2; idx < line_li.length; ++idx) {
      const line = line_li[idx]
      if (!line.startsWith('|')) break
      row_li.push(
        line
          .slice(1, -1)
          .split('|')
          .map((cell) => {
            const link = cell.match(/\[[^\]]*\]\(([^)]+)\)/)
            return (link ? link[1] : cell).trim()
          })
      )
    }
    return row_li
  },
  cardMeta = (md_text) => {
    const line_li = md_text.split('\n'),
      head = line_li.findIndex((line) => line.startsWith('# ')),
      first = line_li.findIndex((line) => SECTION_RE.test(line)),
      // The header fields sit between the title and the first section.
      field_li = line_li.slice(head + 1, first < 0 ? undefined : first),
      dep_text = valueOf(field_li, HEAD_KEY_LI[2])
    return {
      title: (line_li[head] ?? '').replace(TITLE_RE, '$1').trim(),
      pkg_text: valueOf(field_li, HEAD_KEY_LI[0]),
      file_text: valueOf(field_li, HEAD_KEY_LI[1]),
      dep_text,
      dep_li: [...dep_text.matchAll(DEP_RE)].map((hit) => hit[1]),
      key_li: field_li.flatMap((line) => line.match(KEY_RE)?.slice(1) ?? []),
      section_li: line_li.flatMap(
        (line) => line.match(SECTION_RE)?.slice(1) ?? []
      )
    }
  },
  // Every state is scanned so a dependency may point at a card that already
  // left `todo/`, and so the phase README tables can follow cards around.
  cardScan = async (issue_dir = ISSUE_DIR) => {
    const card_li = []
    for (const state of ISSUE_STATE_LI) {
      const state_dir = join(issue_dir, state)
      if (!existsSync(state_dir)) continue
      const entry_li = await readdir(state_dir, { withFileTypes: true })
      for (const entry of entry_li) {
        if (!entry.isDirectory() || !entry.name.match(PHASE_DIR_RE)) continue
        const dir = join(state_dir, entry.name)
        for (const name of (await readdir(dir)).sort()) {
          if (!name.endsWith(MD_EXT) || name === README) continue
          const path = join(dir, name)
          card_li.push({
            ...cardMeta(await read(path)),
            path,
            state,
            dir_name: entry.name,
            name,
            id: idOf(name)
          })
        }
      }
    }
    return card_li.sort((a, b) => a.id.localeCompare(b.id))
  },
  // Phase directories are collected from `todo/`, where their READMEs live.
  phaseLi = async (issue_dir = ISSUE_DIR) => {
    const todo_dir = join(issue_dir, 'todo')
    if (!existsSync(todo_dir)) return []
    return (await readdir(todo_dir, { withFileTypes: true }))
      .filter((entry) => entry.isDirectory() && entry.name.match(PHASE_DIR_RE))
      .map((entry) => entry.name)
      .sort()
  },
  phaseReadme = (issue_dir, dir_name) =>
    join(issue_dir, 'todo', dir_name, README)
