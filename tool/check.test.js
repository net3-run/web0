import { afterEach, expect, test } from 'bun:test'
import cmdRun from './lib/cmdRun.js'
import { mkdir, mkdtemp, rm, writeFile } from 'node:fs/promises'
import { dirname, join, resolve } from 'node:path'
import read from '@1-/read'
import { cardScan, HEAD_KEY_LI, SECTION_LI } from './issueCard.js'
import { planCheck, summaryCheck } from './issuePlanCheck.js'
import { issueRefCheck, scanRef } from './issueRefCheck.js'
import {
  gniCheck,
  implyCheck,
  presetCheck,
  tableCheck
} from './featureMatrixCheck.js'
import { FEATURE_LI, IMPLY_LI, PRESET_LI } from '../script/featureTable.js'
import { flagGniText, gniText } from '../script/gnGen.js'

const tmp_li = [],
  // A card is given as [file name without extension, dependency text, extra
  // lines, header keys]; every other part of the format is filled in as valid.
  cardText = (name, dep_text = '无', extra_li = [], key_li = HEAD_KEY_LI) =>
    [
      '# ' + name.slice(0, 4) + ' demo',
      '',
      // The dependency text is the one header value that carries the fixture.
      ...key_li.map(
        (key) => key + ': ' + (key === HEAD_KEY_LI[2] ? dep_text : 'demo')
      ),
      '',
      ...SECTION_LI.flatMap((title) => ['## ' + title, '', 'x']),
      ...extra_li,
      ''
    ].join('\n'),
  setup = async (prefix, tree_li) => {
    const base = await mkdtemp(prefix)
    tmp_li.push(base)
    for (const [state, dir_name, card_li] of tree_li) {
      const dir = join(base, 'issue', state, dir_name)
      await mkdir(dir, { recursive: true })
      for (const [name, dep_text, extra_li, key_li] of card_li)
        await writeFile(
          join(dir, name + '.md'),
          cardText(name, dep_text, extra_li, key_li)
        )
    }
    return base
  },
  readmeWrite = (base, phase_row_li, card_row_li) =>
    Promise.all([
      writeFile(
        join(base, 'issue', 'todo', 'README.md'),
        [
          '# plan',
          '',
          '<!-- plan:phase start -->',
          '| 工期 | 名称 | 卡数 | 待开发 | 进行中 | 待审查 | 已归档 |',
          '|---|---|---|---|---|---|---|',
          ...phase_row_li,
          '<!-- plan:phase end -->',
          ''
        ].join('\n')
      ),
      writeFile(
        join(base, 'issue', 'todo', '02_phase', 'README.md'),
        [
          '# P02 demo',
          '',
          '| 编号 | 主题 | 前置依赖 |',
          '|---|---|---|',
          ...card_row_li,
          ''
        ].join('\n')
      )
    ]),
  PHASE_ROW = '| P02 | [demo](./02_phase/README.md) | 2 | 1 | 0 | 1 | 0 |',
  CARD_ROW_LI = [
    '| 0201 | [first](./0201_first.md) | 无 |',
    '| 0202 | [second](../../done/02_phase/0202_second.md) | `0201` |'
  ],
  VALID_TREE_LI = [
    ['todo', '02_phase', [['0201_first']]],
    ['done', '02_phase', [['0202_second', '`0201`']]]
  ],
  // The fixture of the feature matrix and the preset table of index.md, with
  // the two features and two presets of the fixture table below.
  INDEX_MD = [
    '<!-- feature:start -->',
    '| 类别 | 特性 | 机制 | 裁剪方式 | 负责卡 |',
    '|---|---|---|---|---|',
    '| 执行引擎 | `jit` | Tier A | x | 0403 |',
    '| | `jit-baseline` | Tier A | x | 0501 |',
    '<!-- feature:end -->',
    '<!-- preset:start -->',
    '| 预设 | 包含 |',
    '|---|---|',
    '| `preset-minimal` | `jit` |',
    '| `preset-standard` | `jit`、`preset-minimal`、`svg` |',
    '<!-- preset:end -->',
    ''
  ].join('\n'),
  TABLE_LI = [
    { feature: 'jit', tier: 1, card_li: ['0403'] },
    { feature: 'jit-baseline', tier: 1, card_li: ['0501'] },
    { feature: 'preset-minimal', card_li: [], is_preset: true }
  ],
  PRESET_FIX_LI = [
    ['preset-minimal', ['jit']],
    ['preset-standard', ['preset-minimal', 'svg']]
  ],
  CARD_LI = [{ id: '0403' }, { id: '0501' }],
  codeLi = (err_li) => err_li.map(([code]) => code)

afterEach(async () => {
  for (const dir of tmp_li) await rm(dir, { recursive: true, force: true })
  tmp_li.length = 0
})

test('planCheck accepts cards across states', async () => {
  const base = await setup('/tmp/blink-plan-', VALID_TREE_LI)
  expect(planCheck(await cardScan(join(base, 'issue')))).toEqual([])
})

test('planCheck reports id, header, section, dependency and loop errors', async () => {
  const base = await setup('/tmp/blink-plan-', [
    [
      'todo',
      '02_phase',
      [
        ['0201_first'],
        ['0201_twice'],
        ['0301_stray'],
        ['0202_unknown', '`0299`'],
        ['0203_head', '无', [], ['目标文件', '目标包', '前置依赖']],
        ['0204_tail', '无', ['## 六、多余']],
        ['0205_loop_a', '`0206`'],
        ['0206_loop_b', '`0205`、`0201`']
      ]
    ]
  ])
  const err_li = planCheck(await cardScan(join(base, 'issue')))
  expect(codeLi(err_li)).toEqual([2, 3, 4, 2, 5, 6])
  expect(err_li.map(([, name]) => name)).toEqual([
    '0201_twice.md',
    '0203_head.md',
    '0204_tail.md',
    '0301_stray.md',
    '0202_unknown.md',
    '0205 -> 0206 -> 0205'
  ])
})

test('summaryCheck follows the tree, then reports a stale count and row', async () => {
  const issue_dir = join(
    await setup('/tmp/blink-plan-', VALID_TREE_LI),
    'issue'
  )
  await readmeWrite(dirname(issue_dir), [PHASE_ROW], CARD_ROW_LI)
  expect(await summaryCheck(await cardScan(issue_dir), issue_dir)).toEqual([])
  await readmeWrite(
    dirname(issue_dir),
    [PHASE_ROW.replace('| 1 | 0 |', '| 0 | 1 |')],
    [CARD_ROW_LI[0], CARD_ROW_LI[1].replace('`0201`', '`0203`')]
  )
  const err_li = await summaryCheck(await cardScan(issue_dir), issue_dir)
  expect(codeLi(err_li)).toEqual([7, 8])
})

test('scanRef tells a broken reference from a pending local path', async () => {
  const base = await setup('/tmp/blink-ref-', VALID_TREE_LI),
    root_dir = join(base, 'repo'),
    ref_dir = join(base, 'git'),
    src_dir = join(root_dir, 'engine', 'src')
  await mkdir(join(ref_dir, 'v8'), { recursive: true })
  await mkdir(join(root_dir, 'issue'), { recursive: true })
  await Promise.all([
    writeFile(join(ref_dir, 'v8', 'a.cc'), 'x\ny\n'),
    writeFile(join(ref_dir, 'v8', 'empty.cc'), ''),
    writeFile(join(root_dir, 'issue', 'index.md'), 'ok')
  ])
  // Without the source tree its paths wait for the sync.
  const before = await scanRef(
    '- `./engine/src/soon.cc`\n',
    root_dir,
    join(root_dir, 'issue')
  )
  expect(before).toEqual({
    bad_li: [],
    pending_li: [[1, './engine/src/soon.cc']],
    total: 1
  })
  await mkdir(src_dir, { recursive: true })
  await writeFile(join(src_dir, 'a.cc'), 'x\ny\n')
  const { bad_li, pending_li, total } = await scanRef(
    [
      '- `../git/v8/a.cc:2`',
      '- `../git/v8/a.cc:3`',
      '- `../git/v8/a.cc:1-5`',
      '- `../git/v8`',
      '- `../git/v8:1`',
      '- `../git/v8/empty.cc:1`',
      '- `../git/v8/nope.cc`',
      // The tree is here: its missing file is a broken pointer.
      '- `./engine/src/a.cc:2`',
      '- `./engine/src/a.cc:3`',
      '- `./engine/src/nope.cc`',
      '- `./crate/x/lib.rs`',
      '- `./crate/<pkg>/lib.rs`',
      '- `../reweb/tool/x.js`',
      '[ok](index.md) [web](https://x.y/z) [bad](missing.md)',
      ''
    ].join('\n'),
    root_dir,
    join(root_dir, 'issue')
  )
  expect(total).toBe(14)
  expect(bad_li).toEqual([
    [2, '../git/v8/a.cc:3', 'line out of range'],
    [3, '../git/v8/a.cc:1-5', 'line out of range'],
    [5, '../git/v8:1', 'is a directory'],
    [6, '../git/v8/empty.cc:1', 'line out of range'],
    [7, '../git/v8/nope.cc'],
    [9, './engine/src/a.cc:3', 'line out of range'],
    [10, './engine/src/nope.cc'],
    [13, '../reweb/tool/x.js'],
    [14, 'missing.md']
  ])
  expect(pending_li).toEqual([[11, './crate/x/lib.rs']])
})

test('issueRefCheck walks markdown files and strict mode fails on pending', async () => {
  const root_dir = join(await setup('/tmp/blink-ref-', []), 'repo')
  await mkdir(join(root_dir, 'issue', 'todo', '02_phase'), { recursive: true })
  await writeFile(
    join(root_dir, 'issue', 'todo', '02_phase', '0101.md'),
    '`./crate/soon/lib.rs`\n`../git/gone/a.h`\n'
  )
  const pass = await issueRefCheck(['issue'], root_dir)
  expect(pass.ref_total).toBe(2)
  expect(pass.bad_li.map(([code]) => code)).toEqual([2])
  expect(pass.pending_li.map(([code]) => code)).toEqual([3])
  const strict = await issueRefCheck(['issue'], root_dir, true)
  expect(strict.pending_li).toEqual([])
  expect(strict.bad_li.map(([code]) => code)).toEqual([2, 3])
})

test('tableCheck ties the feature table to the matrix of index.md', () => {
  expect(tableCheck(INDEX_MD, TABLE_LI, CARD_LI)).toEqual([])
  // The matrix hands the JIT baseline to another card.
  expect(
    tableCheck(INDEX_MD.replace('| 0501 |', '| 0502 |'), TABLE_LI, CARD_LI)
  ).toEqual([[3, 'jit-baseline', 'table 0501, matrix 0502']])
  // The owner card does not exist.
  expect(tableCheck(INDEX_MD, TABLE_LI, [CARD_LI[0]])).toEqual([
    [4, 'jit-baseline', '0501']
  ])
  // A feature of the matrix that the table no longer has.
  expect(
    tableCheck(
      INDEX_MD.replace('| | `jit-baseline` | Tier A | x | 0501 |\n', ''),
      TABLE_LI,
      CARD_LI
    )
  ).toEqual([
    [2, 'jit-baseline', 'is missing from the matrix'],
    // Without a row of its own the matrix hands no card over.
    [3, 'jit-baseline', 'table 0501, matrix ']
  ])
  // A feature of the matrix that the table does not know.
  expect(
    tableCheck(
      INDEX_MD.replace(
        '<!-- feature:end -->',
        '| | `foo` | Tier A | x | 0403 |\n<!-- feature:end -->'
      ),
      TABLE_LI,
      CARD_LI
    )
  ).toEqual([[2, 'foo', 'the matrix names it, the table does not']])
  // A feature the matrix lists twice.
  expect(
    tableCheck(
      INDEX_MD.replace(
        '<!-- feature:end -->',
        '| | `jit` | Tier A | x | 0403 |\n<!-- feature:end -->'
      ),
      TABLE_LI,
      CARD_LI
    )
  ).toEqual([[2, 'issue/index.md', 'a feature is listed twice']])
  // A feature the table lists twice. The duplicate list drops the baseline,
  // so the matrix view misses it as well.
  expect(
    codeLi(tableCheck(INDEX_MD, [TABLE_LI[0], TABLE_LI[0]], CARD_LI))
  ).toEqual([2, 2])
})

test('presetCheck ties PRESET_LI to the preset table of index.md', () => {
  expect(presetCheck(INDEX_MD, PRESET_FIX_LI, new Set())).toEqual([])
  // A member the expansion does not produce.
  expect(
    presetCheck(
      INDEX_MD.replace('`jit`、`preset-minimal`、`svg`', '`preset-minimal`'),
      PRESET_FIX_LI,
      new Set()
    )
  ).toEqual([[5, 'preset-standard', 'the members differ']])
  // A preset of the table the matrix does not have, and the reverse.
  expect(
    presetCheck(
      INDEX_MD.replace(
        '| `preset-standard` | `jit`、`preset-minimal`、`svg` |\n',
        ''
      ),
      PRESET_FIX_LI,
      new Set()
    ).map(([, name]) => name)
  ).toEqual(['preset-standard'])
  expect(
    presetCheck(
      INDEX_MD.replace(
        '<!-- preset:end -->',
        '| `preset-small` | `svg` |\n<!-- preset:end -->'
      ),
      PRESET_FIX_LI,
      new Set()
    )
  ).toEqual([[5, 'preset-small', 'the matrix names it, the table does not']])
  // A preset must not expand into a feature iOS refuses.
  expect(presetCheck(INDEX_MD, PRESET_FIX_LI, new Set(['jit']))).toEqual([
    [6, 'preset-minimal', 'expands into jit'],
    [6, 'preset-standard', 'expands into jit']
  ])
})

test('implyCheck reports unknown features and cycles', () => {
  const name_set = new Set(['jit', 'jit-baseline'])
  expect(implyCheck([['jit-baseline', ['jit']]], name_set)).toEqual([])
  expect(implyCheck([['jit-baseline', ['jit', 'nope']]], name_set)).toEqual([
    [7, 'jit-baseline -> jit, nope', 'not a feature: nope']
  ])
  expect(
    implyCheck(
      [
        ['jit-baseline', ['jit']],
        ['jit', ['jit-baseline']]
      ],
      name_set
    ).map(([code, what]) => what)
  ).toEqual(['jit-baseline', 'jit'])
})

test('the real matrix, the presets and the gni of the repo agree', async () => {
  const root_dir = resolve(import.meta.dirname, '..'),
    index_md = await read(join(root_dir, 'issue', 'index.md')),
    card_li = await cardScan(join(root_dir, 'issue')),
    ios_ban_set = new Set(
      FEATURE_LI.filter((entry) => entry.is_ios_ban).map(
        (entry) => entry.feature
      )
    ),
    name_set = new Set(FEATURE_LI.map((entry) => entry.feature))
  expect(tableCheck(index_md, FEATURE_LI, card_li)).toEqual([])
  expect(presetCheck(index_md, PRESET_LI, ios_ban_set)).toEqual([])
  expect(implyCheck(IMPLY_LI, name_set)).toEqual([])
  // The generated files on disk are what the table generates.
  const gni_path = join(root_dir, 'embed', 'blink_wv.gni'),
    flag_gni_path = join(root_dir, 'embed', 'blink_wv_flag.gni')
  expect(
    await Promise.all(
      [
        [gni_path, gniText],
        [flag_gni_path, flagGniText]
      ].map(async ([path, of]) => gniCheck(path, await read(path), of))
    )
  ).toEqual([[], []])
  expect(gniCheck(gni_path, '', gniText)).toEqual([
    8,
    gni_path,
    'run bun script/gnGen.js --gni'
  ])
  // The command line joins the lists into its report.
  const [code, out] = await cmdRun(
    [process.execPath, join(root_dir, 'tool/featureMatrixCheck.js')],
    root_dir
  )
  expect([code, out.trim()]).toEqual([0, 'feature: errors 0'])
})
