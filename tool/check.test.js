import { expect, test } from 'bun:test'
import { mkdir, writeFile } from 'node:fs/promises'
import { dirname, join } from 'node:path'
import read from '@1-/read'
import { ISSUE_DIR } from '../lib/path.js'
import { scriptRun, testOf } from '../lib/test.js'
import { HEAD_KEY_LI, SECTION_LI, cardScan } from './lib/issueCard.js'
import { planCheck, summaryCheck } from './lib/planCheck.js'
import { issueRefCheck, refScan } from './lib/refCheck.js'
import {
  ERR_GEN_STALE,
  argReadSet,
  genCheck,
  genCheckLi,
  implyCheck,
  presetCheck,
  tableCheck
} from './lib/featureCheck.js'
import { GEN_LI } from '../script/lib/gnArg.js'
import {
  FEATURE_LI,
  IMPLY_LI,
  PRESET_LI,
  iosBanNameLi,
  nameLi,
  presetNameLi
} from '../script/lib/featureTable.js'

const tmpMake = testOf(),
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
    const base = await tmpMake(prefix)
    for (const [state, card_li] of tree_li) {
      const dir = join(base, 'issue', state)
      await mkdir(dir, { recursive: true })
      for (const [name, dep_text, extra_li, key_li] of card_li)
        await writeFile(
          join(dir, name + '.md'),
          cardText(name, dep_text, extra_li, key_li)
        )
    }
    return base
  },
  // The plan table of `todo/README.md`, with its summary line on top.
  readmeWrite = (base, phase_row_li, summary_text = '共 1 个工期、2 张卡。') =>
    writeFile(
      join(base, 'issue', 'todo', 'README.md'),
      [
        '# plan',
        '',
        summary_text,
        '',
        '<!-- plan:phase start -->',
        '| 工期 | 名称 | 卡数 | 待开发 | 进行中 | 待审查 | 已归档 |',
        '|---|---|---|---|---|---|---|',
        ...phase_row_li,
        '<!-- plan:phase end -->',
        ''
      ].join('\n')
    ),
  PHASE_ROW = '| P02 | demo | 2 | 1 | 0 | 1 | 0 |',
  VALID_TREE_LI = [
    ['todo', [['0201_first']]],
    ['done', [['0202_second', '`0201`']]]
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
    '| `preset-standard` | `jit`、`preset-minimal`、`jit-baseline` |',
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
    ['preset-standard', ['preset-minimal', 'jit-baseline']]
  ],
  CARD_LI = [{ id: '0403' }, { id: '0501' }],
  codeLi = (err_li) => err_li.map(([code]) => code)

test('planCheck accepts cards across states', async () => {
  const base = await setup('/tmp/web0-plan-', VALID_TREE_LI)
  expect(planCheck(await cardScan(join(base, 'issue')))).toEqual([])
})

test('planCheck reports id, header, section, dependency and loop errors', async () => {
  const base = await setup('/tmp/web0-plan-', [
    [
      'todo',
      [
        ['0201_first'],
        ['0201_twice'],
        ['0001_stray'],
        ['0202_unknown', '`0299`'],
        ['0203_head', '无', [], ['目标文件', '目标包', '前置依赖']],
        ['0204_tail', '无', ['## 六、多余']],
        ['0205_loop_a', '`0206`'],
        ['0206_loop_b', '`0205`、`0201`']
      ]
    ]
  ])
  const err_li = planCheck(await cardScan(join(base, 'issue')))
  expect(codeLi(err_li)).toEqual([2, 2, 3, 4, 5, 6])
  expect(err_li.map(([, name]) => name)).toEqual([
    '0001_stray.md',
    '0201_twice.md',
    '0203_head.md',
    '0204_tail.md',
    '0202_unknown.md',
    '0205 -> 0206 -> 0205'
  ])
})

test('planCheck accepts a phase above 18 and a new phase row', async () => {
  const base = await setup('/tmp/web0-plan-', [
    ['todo', [['1901_new_phase']]],
    ['done', [['1902_new_phase_done']]]
  ])
  expect(planCheck(await cardScan(join(base, 'issue')))).toEqual([])
})

test('summaryCheck follows the tree, then reports a stale count and row', async () => {
  const issue_dir = join(await setup('/tmp/web0-plan-', VALID_TREE_LI), 'issue')
  await readmeWrite(dirname(issue_dir), [PHASE_ROW])
  expect(await summaryCheck(await cardScan(issue_dir), issue_dir)).toEqual([])
  await readmeWrite(dirname(issue_dir), [
    PHASE_ROW.replace('| 1 | 0 | 1 |', '| 0 | 1 | 1 |')
  ])
  expect(
    codeLi(await summaryCheck(await cardScan(issue_dir), issue_dir))
  ).toEqual([8])
  // A row of a phase the tree does not have.
  await readmeWrite(dirname(issue_dir), [
    PHASE_ROW,
    '| P03 | ghost | 0 | 0 | 0 | 0 | 0 |'
  ])
  expect(
    codeLi(await summaryCheck(await cardScan(issue_dir), issue_dir))
  ).toEqual([8])
  // The summary line disagrees with the tree.
  await readmeWrite(dirname(issue_dir), [PHASE_ROW], '共 2 个工期、2 张卡。')
  expect(
    codeLi(await summaryCheck(await cardScan(issue_dir), issue_dir))
  ).toEqual([8])
})

test('refScan tells a broken reference from a pending local path', async () => {
  const base = await setup('/tmp/web0-ref-', VALID_TREE_LI),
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
  const before = await refScan(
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
  const { bad_li, pending_li, total } = await refScan(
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
  const root_dir = join(await setup('/tmp/web0-ref-', []), 'repo')
  await mkdir(join(root_dir, 'issue', 'todo'), { recursive: true })
  await writeFile(
    join(root_dir, 'issue', 'todo', '0101.md'),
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
  const name_set = new Set(['jit', 'jit-baseline', 'preset-minimal']),
    preset_set = new Set(['preset-minimal'])
  expect(presetCheck(INDEX_MD, PRESET_FIX_LI, [], new Set(), name_set)).toEqual(
    []
  )
  // A member the expansion does not produce.
  expect(
    presetCheck(
      INDEX_MD.replace(
        '`jit`、`preset-minimal`、`jit-baseline`',
        '`preset-minimal`'
      ),
      PRESET_FIX_LI,
      [],
      new Set(),
      name_set
    )
  ).toEqual([[5, 'preset-standard', 'the members differ']])
  // A preset of the table the matrix does not have, and the reverse.
  expect(
    presetCheck(
      INDEX_MD.replace(
        '| `preset-standard` | `jit`、`preset-minimal`、`jit-baseline` |\n',
        ''
      ),
      PRESET_FIX_LI,
      [],
      new Set(),
      name_set
    ).map(([, name]) => name)
  ).toEqual(['preset-standard'])
  expect(
    presetCheck(
      INDEX_MD.replace(
        '<!-- preset:end -->',
        '| `preset-small` | `svg` |\n<!-- preset:end -->'
      ),
      PRESET_FIX_LI,
      [],
      new Set(),
      name_set
    )
  ).toEqual([[5, 'preset-small', 'the matrix names it, the table does not']])
  // A preset must not expand into a feature iOS refuses.
  expect(
    presetCheck(INDEX_MD, PRESET_FIX_LI, [], new Set(['jit']), name_set)
  ).toEqual([
    [6, 'preset-minimal', 'expands into jit'],
    [6, 'preset-standard', 'expands into jit']
  ])
  // The implications close before the check: jit-baseline pulls the JIT in.
  expect(
    presetCheck(
      INDEX_MD.replace(
        '| `preset-minimal` | `jit` |',
        '| `preset-minimal` | `jit-baseline` |'
      ),
      [['preset-minimal', ['jit-baseline']], PRESET_FIX_LI[1]],
      [['jit-baseline', ['jit']]],
      new Set(['jit']),
      name_set
    )
  ).toEqual([
    [6, 'preset-minimal', 'expands into jit'],
    [6, 'preset-standard', 'expands into jit']
  ])
  // A member that is neither a feature nor a preset of the table.
  expect(
    presetCheck(
      INDEX_MD.replace(
        '| `preset-standard` | `jit`、`preset-minimal`、`jit-baseline` |',
        '| `preset-standard` | `jit`、`preset-minimal`、`nope` |'
      ),
      [
        ['preset-minimal', ['jit']],
        ['preset-standard', ['preset-minimal', 'nope']]
      ],
      [],
      new Set(),
      name_set
    )
  ).toEqual([[9, 'preset-standard', 'nope is not in the table']])
  // A preset named twice in the table.
  expect(
    presetCheck(
      INDEX_MD,
      [...PRESET_FIX_LI, PRESET_FIX_LI[0]],
      [],
      new Set(),
      name_set
    )
  ).toEqual([[5, 'preset-minimal', 'is listed twice in the table']])
})

test('implyCheck reports unknown features, preset names, duplicates and cycles', () => {
  const name_set = new Set(['jit', 'jit-baseline', 'preset-minimal']),
    preset_set = new Set(['preset-minimal'])
  expect(implyCheck([['jit-baseline', ['jit']]], name_set, preset_set)).toEqual(
    []
  )
  expect(
    implyCheck([['jit-baseline', ['jit', 'nope']]], name_set, preset_set)
  ).toEqual([[7, 'jit-baseline -> jit, nope', 'not a feature: nope']])
  // An implication on a preset would shadow the members of the preset in
  // the expansion map of gnGen.js.
  expect(
    implyCheck([['jit-baseline', ['preset-minimal']]], name_set, preset_set)
  ).toEqual([[7, 'jit-baseline', 'names the preset preset-minimal']])
  // A feature named twice, the second entry would silently win.
  expect(
    implyCheck(
      [
        ['jit-baseline', ['jit']],
        ['jit-baseline', ['preset-minimal']]
      ],
      name_set,
      preset_set
    )
  ).toEqual([
    [7, 'jit-baseline', 'is named twice'],
    [7, 'jit-baseline', 'names the preset preset-minimal']
  ])
  expect(
    implyCheck(
      [
        ['jit-baseline', ['jit']],
        ['jit', ['jit-baseline']]
      ],
      name_set,
      preset_set
    ).map(([code, what]) => what)
  ).toEqual(['jit-baseline', 'jit'])
})

test('argReadSet reads whole words from BUILD.gn and .gni only', async () => {
  const src = join(await tmpMake('src-'), 'src')
  await mkdir(join(src, 'build'), { recursive: true })
  await writeFile(
    join(src, 'build', 'args.gni'),
    'read_arg = true\nread_arg_more = false\n'
  )
  await writeFile(join(src, 'BUILD.gn'), 'x = "read_arg"\n')
  // Not a build file of the walk.
  await writeFile(join(src, 'read_arg.gn'), 'read_arg = true\n')
  // `read_arg_more` is another word, `read_arg.gn` another file.
  expect(await argReadSet(src, ['read_arg', 'dead_arg'])).toEqual(
    new Set(['read_arg'])
  )
})

test('the real matrix, the presets and the generated files agree', async () => {
  const index_md = await read(join(ISSUE_DIR, 'index.md')),
    name_set = new Set(nameLi(FEATURE_LI))
  expect(tableCheck(index_md, FEATURE_LI, await cardScan())).toEqual([])
  expect(
    presetCheck(
      index_md,
      PRESET_LI,
      IMPLY_LI,
      new Set(iosBanNameLi(FEATURE_LI)),
      name_set
    )
  ).toEqual([])
  expect(
    implyCheck(IMPLY_LI, name_set, new Set(presetNameLi(FEATURE_LI)))
  ).toEqual([])
  // The generated files on disk are what the table generates.
  expect(await genCheckLi()).toEqual([])
  const [gen_path, genText] = GEN_LI[0]
  // A list of error tuples, as `errLiShow` reads it: a bare tuple in the
  // list was taken apart there, and the check crashed instead of reporting.
  expect(genCheck(gen_path, '', genText)).toEqual([
    [ERR_GEN_STALE, gen_path, 'run bun script/gnGen.js --gen']
  ])
  expect((await genCheckLi()).every(Array.isArray)).toBe(true)
  // The command line joins the lists into its report.
  const [code, out] = await scriptRun('tool/featureMatrixCheck.js')
  expect([code, out.trim()]).toEqual([0, 'feature: errors 0'])
})
