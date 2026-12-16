#!/usr/bin/env -S bun
import { join } from 'node:path'
import read from '@1-/read'
import write from '@3-/write'

// The exports of `embed/plugin/builtin.cc` are the one table of the builtin
// modules. This script writes their documentation, and checks that the two
// sections of the README name the same exports, in the same order.

const ROOT = join(import.meta.dirname, '..'),
  BUILTIN = join(ROOT, 'embed/plugin/builtin.cc'),
  DOC = join(ROOT, 'doc/builtin.md'),
  README_LI = [join(ROOT, 'README.md'), join(ROOT, 'i18n/zh/README.md')],
  MARK = '导出名单：',
  CALLER = [
    ['kCallerMain', 'main'],
    ['kCallerPage', 'page'],
    ['kCallerWorker', 'worker']
  ],
  PLATFORM = [
    ['kDesktop', '桌面'],
    ['kMobile', '移动端']
  ]

// The entries of the `BuiltinExport` table `name`, as [name, cap, caller].
const exportLi = (text, name) => {
  const start = text.indexOf('constexpr BuiltinExport ' + name + '[] = {'),
    body = text.slice(start, text.indexOf('};', start)),
    row = /^\s*\{"([^"]+)",\s*"([^"]*)",\s*([^}]+)\},?\s*$/gm
  return [...body.matchAll(row)].map((at) => [at[1], at[2], at[3].trim()])
}

// The names of a caller expression, as `main, page, worker`.
const callerText = (expr) =>
  expr
    .split('|')
    .map((bit) => {
      const at = CALLER.find(([key]) => key === bit.trim())
      if (!at) throw new Error('unknown caller: ' + bit.trim())
      return at[1]
    })
    .join(', ')

// The modules of the client, as [name, platform].
const moduleLi = (text) => {
  const start = text.indexOf('constexpr BuiltinModule kBuiltinModuleLi[] = {'),
    body = text.slice(start, text.indexOf('};', start)),
    row = /^\s*\{"([^"]+)",[^,]+,\s*([^,]+),/gm
  return [...body.matchAll(row)].map((at) => {
    const platform = at[2].includes('kBuiltinPlatformAll')
      ? '桌面、移动端'
      : at[2].includes('kDesktop')
        ? '桌面'
        : '移动端'
    return [at[1], platform]
  })
}

const docText = (text) => {
  const exportOf = (name) => exportLi(text, name),
    out = [
      '# 内置模块的导出',
      '',
      '由 `embed/plugin/builtin.cc` 的导出表生成，勿手改；改表后运行',
      '`bun script/builtinDoc.js`。`bun script/builtinDoc.js --check` 校验本文件',
      '与 README 的导出名单。',
      ''
    ]
  for (const [name, platform] of moduleLi(text)) {
    const table = name === 'window' ? 'kWindowExportLi' : 'kAppExportLi'
    out.push(
      '## web0:' + name,
      '',
      '平台：' + platform + '。',
      '',
      '| 导出 | 能力 | 调用方 |',
      '|---|---|---|'
    )
    for (const [exportName, cap, caller] of exportOf(table))
      out.push(
        '| `' + exportName + '` | ' + (cap ? '`' + cap + '`' : '—') +
          ' | ' + callerText(caller) + ' |'
      )
    out.push('')
  }
  return out.join('\n')
}

// The names of the `MARK` list of the `web0:<name>` bullet of a README.
const readmeLi = (text, name) => {
  const bullet = text
    .split('\n')
    .find((line) => line.startsWith('- `web0:' + name + '`'))
  if (!bullet) throw new Error('no `web0:' + name + '` bullet')
  const at = bullet.indexOf(MARK)
  if (at < 0) throw new Error('no ' + MARK + ' in `web0:' + name + '`')
  const tail = bullet.slice(at + MARK.length),
    end = tail.indexOf('。')
  if (end < 0) throw new Error('no end of ' + MARK + ' in `web0:' + name + '`')
  return tail
    .slice(0, end)
    .split('、')
    .map((item) => item.replaceAll('`', '').trim())
    .filter(Boolean)
}

const sameLi = (want, got) =>
  want.length === got.length && want.every((name, at) => name === got[at])

const listCheck = (file, text, name, want) => {
  const got = readmeLi(text, name),
    missing = want.filter((item) => !got.includes(item)),
    extra = got.filter((item) => !want.includes(item))
  if (sameLi(want, got)) return []
  return [
    file + ': web0:' + name + ' 的导出名单与表不一致' +
      (missing.length ? '，缺 ' + missing.join(', ') : '') +
      (extra.length ? '，多 ' + extra.join(', ') : '') +
      (missing.length || extra.length ? '' : '（顺序不同）')
  ]
}

if (import.meta.main) {
  const text = await read(BUILTIN),
    doc = docText(text),
    is_check = process.argv.includes('--check')
  if (!is_check) {
    await write(DOC, doc)
    console.log('write: doc/builtin.md')
    process.exit(0)
  }
  const error_li = []
  if ((await read(DOC)) !== doc)
    error_li.push('doc/builtin.md 与表不一致，运行 bun script/builtinDoc.js')
  for (const file of README_LI) {
    const readme = await read(file)
    for (const [name] of moduleLi(text)) {
      const table = name === 'window' ? 'kWindowExportLi' : 'kAppExportLi',
        want = exportLi(text, table).map(([exportName]) => exportName)
      error_li.push(...listCheck(file.slice(ROOT.length + 1), readme, name, want))
    }
  }
  if (error_li.length) {
    console.error(error_li.join('\n'))
    process.exit(1)
  }
  console.log('builtin doc: ok')
}
