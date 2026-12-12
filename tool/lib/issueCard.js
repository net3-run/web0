import { existsSync } from 'node:fs'
import { readdir } from 'node:fs/promises'
import { join } from 'node:path'
import read from '@1-/read'
import { MD_EXT, README, idLi } from '../../lib/md.js'
import { ISSUE_DIR } from '../../lib/path.js'

// The format of a card: its file name, its header and its five sections.

const // A card file is `PPMM_topic.md` and lives directly in one state directory.
  ID_RE = /^(\d{4})_/,
  TITLE_RE = /^# (.+)$/,
  KEY_RE = /^([\u4e00-\u9fff]+):/,
  SECTION_RE = /^## (.+)$/,
  valueOf = (line_li, key) =>
    line_li
      .find((line) => line.startsWith(key + ':'))
      ?.slice(key.length + 1)
      .trim() ?? '',
  idOf = (name) => name.match(ID_RE)?.[1] ?? '',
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
      dep_li: idLi(dep_text),
      key_li: field_li.flatMap((line) => line.match(KEY_RE)?.slice(1) ?? []),
      section_li: line_li.flatMap(
        (line) => line.match(SECTION_RE)?.slice(1) ?? []
      )
    }
  }

export const // The five sections of a card, in order, and the three header fields.
  SECTION_LI = [
    '一、闭环目标',
    '二、核心设计与规范要求',
    '三、测试',
    '四、相对参考路径',
    '五、验收标准与执行命令'
  ],
  HEAD_KEY_LI = ['目标包', '目标文件', '前置依赖'],
  // A card moves todo -> ing -> done -> reviewed.
  ISSUE_STATE_LI = ['todo', 'ing', 'done', 'reviewed'],
  // The phase of a card is the first two digits of its id, 01..18.
  PHASE_ID_LI = ['01', '18'],
  phaseOf = (id) => id.slice(0, 2),
  isPhase = (phase) => phase >= PHASE_ID_LI[0] && phase <= PHASE_ID_LI[1],
  // Every state is scanned so a dependency may point at a card that already
  // left `todo/`; a card sits directly in its state directory.
  cardScan = async (issue_dir = ISSUE_DIR) => {
    const card_li = []
    for (const state of ISSUE_STATE_LI) {
      const state_dir = join(issue_dir, state)
      if (!existsSync(state_dir)) continue
      for (const name of (await readdir(state_dir)).sort()) {
        if (!name.endsWith(MD_EXT) || name === README) continue
        const path = join(state_dir, name)
        card_li.push({
          ...cardMeta(await read(path)),
          path,
          state,
          name,
          id: idOf(name)
        })
      }
    }
    return card_li.sort((a, b) => a.id.localeCompare(b.id))
  },
  // The phases in play: one per distinct two-digit prefix of a card id.
  phaseLi = (card_li) =>
    [...new Set(card_li.map((card) => phaseOf(card.id)).filter(isPhase))].sort()
