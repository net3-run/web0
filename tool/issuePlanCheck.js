#!/usr/bin/env -S bun
import { existsSync } from 'node:fs'
import { dirname, join, relative, resolve } from 'node:path'
import read from '@1-/read'
import { ISSUE_DIR, ROOT } from './lib/repo.js'
import {
  HEAD_KEY_LI,
  ISSUE_STATE_LI,
  SECTION_LI,
  cardScan,
  mdRowLi,
  phaseLi,
  phaseReadme
} from './issueCard.js'

const USAGE = 'usage: ./tool/issuePlanCheck.js [issue_dir]',
  PHASE_MARK_LI = ['<!-- plan:phase start -->', '<!-- plan:phase end -->'],
  PHASE_HEAD = '| 工期 | 名称 |',
  CARD_HEAD = '| 编号 | 主题 | 前置依赖 |',
  DEP_RE = /\b(\d{4})\b/g,
  ERR_CHECK_FAIL = 1, // exit code once any error was found
  ERR_CARD_ID = 2, // file name, phase or title disagrees with the id
  ERR_CARD_HEAD = 3, // header is not the three fields in order
  ERR_CARD_SECTION = 4, // the five sections are missing or out of order
  ERR_DEP_UNKNOWN = 5, // dependency points at no card
  ERR_DEP_LOOP = 6, // dependency cycle
  ERR_README_ROW = 7, // a phase README table row disagrees with its card
  ERR_README_COUNT = 8, // the phase summary counts disagree with the tree
  depOf = (text) => [...text.matchAll(DEP_RE)].map((hit) => hit[1]).sort()

export const planCheck = (card_li) => {
  const err_li = [],
    by_id = new Map()
  for (const card of card_li) {
    const { name, id } = card
    if (!id) {
      err_li.push([ERR_CARD_ID, name, 'file name must be PPMM_topic.md'])
      continue
    }
    if (card.dir_name.slice(0, 2) !== id.slice(0, 2))
      err_li.push([ERR_CARD_ID, name, 'id ' + id + ' is not in its phase'])
    if (!card.title.startsWith(id + ' '))
      err_li.push([ERR_CARD_ID, name, 'title must start with "# ' + id + ' "'])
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
  const color = new Map(),
    loop_set = new Set(),
    visit = (id, path_li) => {
      const state = color.get(id) ?? 0
      if (state === 1) {
        loop_set.add(path_li.slice(path_li.indexOf(id)).concat(id).join(' -> '))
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
}

// The phase README of each phase lists its cards, and the README of `todo/`
// counts them per state; both must follow the tree as cards move around.
export const summaryCheck = async (card_li, issue_dir) => {
  const err_li = [],
    readme_li = [join(issue_dir, 'todo', 'README.md')],
    dir_li = await phaseLi(issue_dir)
  for (const dir_name of dir_li) {
    const readme = phaseReadme(issue_dir, dir_name),
      own_li = card_li.filter((card) => card.dir_name === dir_name),
      row_map = new Map(
        mdRowLi(await read(readme), CARD_HEAD).map((row) => [row[0], row])
      )
    readme_li.push(readme)
    for (const card of own_li) {
      const row = row_map.get(card.id)
      if (!row) {
        err_li.push([ERR_README_ROW, readme, card.id + ' has no row'])
        continue
      }
      if (!existsSync(resolve(dirname(readme), row[1])))
        err_li.push([ERR_README_ROW, readme, card.id + ' link is broken'])
      if (depOf(row[2]).join() !== depOf(card.dep_text).join())
        err_li.push([
          ERR_README_ROW,
          readme,
          card.id + ' dependency column differs'
        ])
    }
    for (const [id] of row_map)
      if (!own_li.some((card) => card.id === id))
        err_li.push([
          ERR_README_ROW,
          readme,
          id + ' is not a card of ' + dir_name
        ])
  }
  const readme = readme_li[0],
    text = await read(readme),
    row_li = mdRowLi(text, PHASE_HEAD)
  for (const mark of PHASE_MARK_LI)
    if (!text.includes(mark))
      err_li.push([ERR_README_COUNT, readme, 'missing ' + mark])
  for (const dir_name of dir_li) {
    const id = 'P' + dir_name.slice(0, 2),
      row = row_li.find((item) => item[0] === id)
    if (!row) {
      err_li.push([ERR_README_COUNT, readme, id + ' has no row'])
      continue
    }
    const own_li = card_li.filter((card) => card.dir_name === dir_name),
      count_li = [
        own_li.length,
        ...ISSUE_STATE_LI.map(
          (state) => own_li.filter((card) => card.state === state).length
        )
      ]
    if (!existsSync(resolve(dirname(readme), row[1])))
      err_li.push([ERR_README_COUNT, readme, id + ' link is broken'])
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
    if (!dir_li.some((dir_name) => 'P' + dir_name.slice(0, 2) === id))
      err_li.push([ERR_README_COUNT, readme, id + ' is not a phase directory'])
  return err_li
}

if (import.meta.main) {
  const [arg, ...rest_li] = Bun.argv.slice(2)
  if (arg === '--help' || arg === '-h') {
    console.log(USAGE)
    process.exit(0)
  }
  if (rest_li.length > 0 || arg?.startsWith('-')) {
    console.error(USAGE)
    process.exit(ERR_CHECK_FAIL)
  }
  const issue_dir = arg ? resolve(ROOT, arg) : ISSUE_DIR,
    card_li = await cardScan(issue_dir),
    err_li = [
      ...planCheck(card_li),
      ...(await summaryCheck(card_li, issue_dir))
    ]
  for (const [code, where, ...data_li] of err_li)
    console.log(
      '✗ [' + code + '] ' + relative(ROOT, where) + ': ' + data_li.join(': ')
    )
  console.log(
    'plan: ' +
      card_li.length +
      ' cards in ' +
      (await phaseLi(issue_dir)).length +
      ' phase dirs, errors ' +
      err_li.length
  )
  process.exit(err_li.length > 0 ? ERR_CHECK_FAIL : 0)
}
