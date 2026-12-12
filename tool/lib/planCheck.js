import { join } from 'node:path'
import read from '@1-/read'
import { README, mdMarkRowLi } from '../../lib/md.js'
import {
  HEAD_KEY_LI,
  ISSUE_STATE_LI,
  SECTION_LI,
  isPhase,
  phaseLi,
  phaseOf
} from './issueCard.js'

// The issue tree as a plan: every card in shape, every dependency known and
// free of cycles, and the plan table of `todo/README.md` following the tree.

const PHASE_MARK_LI = ['<!-- plan:phase start -->', '<!-- plan:phase end -->'],
  PHASE_HEAD = '| 工期 | 名称 |',
  // The summary line above the table: `共 N 个工期、M 张卡。`
  SUMMARY_RE = /共 (\d+) 个工期、(\d+) 张卡/

export const ERR_CARD_ID = 2, // file name, phase or title disagrees with the id
  ERR_CARD_HEAD = 3, // header is not the three fields in order
  ERR_CARD_SECTION = 4, // the five sections are missing or out of order
  ERR_DEP_UNKNOWN = 5, // dependency points at no card
  ERR_DEP_LOOP = 6, // dependency cycle
  ERR_README_COUNT = 8, // the plan table counts disagree with the tree
  planCheck = (card_li) => {
    const err_li = [],
      by_id = new Map()
    for (const card of card_li) {
      const { name, id } = card
      if (!id) {
        err_li.push([ERR_CARD_ID, name, 'file name must be PPMM_topic.md'])
        continue
      }
      if (!isPhase(phaseOf(id)))
        err_li.push([
          ERR_CARD_ID,
          name,
          'phase of id ' + id + ' must be two digits 01..99'
        ])
      if (!card.title.startsWith(id + ' '))
        err_li.push([
          ERR_CARD_ID,
          name,
          'title must start with "# ' + id + ' "'
        ])
      if (by_id.has(id))
        err_li.push([
          ERR_CARD_ID,
          name,
          'duplicate id ' + id + ', first seen in ' + by_id.get(id).name
        ])
      else by_id.set(id, card)
      if (card.key_li.join() !== HEAD_KEY_LI.join())
        err_li.push([
          ERR_CARD_HEAD,
          name,
          'header must be ' +
            HEAD_KEY_LI.join(': ') +
            ':, got ' +
            card.key_li.join(': ')
        ])
      if (card.section_li.join() !== SECTION_LI.join())
        err_li.push([
          ERR_CARD_SECTION,
          name,
          'sections must be ' + SECTION_LI.join(', ')
        ])
    }
    for (const card of card_li)
      for (const dep of card.dep_li)
        if (!by_id.has(dep)) err_li.push([ERR_DEP_UNKNOWN, card.name, dep])
    // Three colour depth first search: 0 unseen, 1 on the path, 2 finished.
    // It names the way round a cycle, the cards on it in their order.
    const color = new Map(),
      loop_set = new Set(),
      visit = (id, path_li) => {
        const state = color.get(id) ?? 0
        if (state === 1) {
          loop_set.add(
            path_li.slice(path_li.indexOf(id)).concat(id).join(' -> ')
          )
          return
        }
        if (state === 2) return
        color.set(id, 1)
        for (const dep of by_id.get(id).dep_li)
          if (by_id.has(dep)) visit(dep, path_li.concat(id))
        color.set(id, 2)
      }
    for (const id of by_id.keys()) visit(id, [])
    for (const loop of loop_set) err_li.push([ERR_DEP_LOOP, loop])
    return err_li
  },
  // The plan table of `todo/README.md` counts the cards of every phase in
  // every state, and its summary line counts phases and cards; both must
  // follow the tree as cards move around.
  summaryCheck = async (card_li, issue_dir) => {
    const err_li = [],
      readme = join(issue_dir, 'todo', README),
      text = await read(readme)
    for (const mark of PHASE_MARK_LI)
      if (!text.includes(mark))
        err_li.push([ERR_README_COUNT, readme, 'missing ' + mark])
    const row_li = mdMarkRowLi(text, PHASE_MARK_LI, PHASE_HEAD),
      phase_li = phaseLi(card_li)
    for (const phase of phase_li) {
      const id = 'P' + phase,
        row = row_li.find((item) => item[0] === id)
      if (!row) {
        err_li.push([ERR_README_COUNT, readme, id + ' has no row'])
        continue
      }
      if (!row[1]) err_li.push([ERR_README_COUNT, readme, id + ' has no name'])
      const own_li = card_li.filter((card) => phaseOf(card.id) === phase),
        count_li = [
          own_li.length,
          ...ISSUE_STATE_LI.map(
            (state) => own_li.filter((card) => card.state === state).length
          )
        ]
      if (row.slice(2).join() !== count_li.join())
        err_li.push([
          ERR_README_COUNT,
          readme,
          id +
            ' counts ' +
            row.slice(2).join('/') +
            ', tree has ' +
            count_li.join('/')
        ])
    }
    for (const [id] of row_li)
      if (!phase_li.some((phase) => 'P' + phase === id))
        err_li.push([ERR_README_COUNT, readme, id + ' names no card phase'])
    const hit = text.match(SUMMARY_RE)
    if (!hit)
      err_li.push([ERR_README_COUNT, readme, 'missing "共 N 个工期、M 张卡"'])
    else if (
      hit[1] !== String(phase_li.length) ||
      hit[2] !== String(card_li.length)
    )
      err_li.push([
        ERR_README_COUNT,
        readme,
        'summary says ' +
          hit[1] +
          ' phases, ' +
          hit[2] +
          ' cards, tree has ' +
          phase_li.length +
          ', ' +
          card_li.length
      ])
    return err_li
  }
