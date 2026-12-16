import { existsSync } from 'node:fs'
import { chmod, mkdir, readFile, stat, writeFile } from 'node:fs/promises'
import { isAbsolute, join } from 'node:path'
import { expect, test } from 'bun:test'
import { scriptRun, testOf } from '../lib/test.js'
import { docText, tyJs, tySplit } from './lib/pluginDoc.js'
import {
  CO_NAME,
  CO_PATH,
  FI_JS_NAME,
  FI_TY,
  FN_ARG_LI,
  FN_DOC,
  FN_FLAG_LI,
  FN_JS_NAME,
  FN_RET,
  FN_RUST_NAME,
  KIND_FIELD,
  KIND_FN,
  KIND_METHOD,
  KIND_OTHER,
  KIND_RESOURCE,
  KIND_STRUCT,
  MT_ARG_LI,
  MT_NAME,
  MT_RECEIVER,
  MT_TYPE,
  RECORD_KIND,
  RE_DOC,
  RE_TYPE,
  RE_TYPE_NAME,
  metaMerge,
  metaParse,
  metaPlugin,
  metaPluginLi,
  splitAt,
  textSplit
} from './lib/pluginMeta.js'
import {
  OPT_CLIENT,
  OPT_MANIFEST,
  OPT_OUT,
  OPT_TARGET,
  OPT_WATCH,
  PLAN_MANIFEST,
  PLAN_OUT,
  PLAN_RELEASE,
  PLAN_SRC,
  PLAN_TARGET,
  artName,
  artOs,
  artifactOf,
  cargoArgv,
  planOf,
  pluginDirOf
} from './lib/pluginBuild.js'
import {
  LOOP_STOP,
  LOOP_TRIGGER,
  buildLoop,
  watchIgnore,
  watchRun
} from './lib/pluginWatch.js'

const tmp = testOf('/tmp/web0-plugin-build-'),
  // A project the stub of cargo builds: a manifest and one source file.
  projMake = async () => {
    const base = await tmp(),
      dir = join(base, 'proj')
    await mkdir(join(dir, 'src'), { recursive: true })
    await writeFile(
      join(dir, 'Cargo.toml'),
      '[package]\nname = "web0_plugin_demo"\nversion = "0.1.0"\n'
    )
    await writeFile(join(dir, 'src', 'lib.rs'), '// the plugin\n')
    return [base, dir]
  },
  // A `cargo` on PATH: it writes the metadata of `mode` and the artifact, and
  // records its arguments. A build of `fresh` answers nothing while the
  // sources are no newer than the artifact, as cargo does.
  stubMake = async (base, mode, lib = 'web0_plugin_demo', os = 'mac') => {
    const bin = join(base, 'bin'),
      cargo = join(bin, 'cargo')
    await mkdir(bin, { recursive: true })
    await writeFile(
      cargo,
      [
        '#!/bin/sh',
        'B="' + base + '"',
        'MODE="' + mode + '"',
        'LIB="' + lib + '"',
        'OS="' + os + '"',
        'CMD="$1"',
        'echo "$*" >> "$B/argv"',
        '[ -f "$WEB0_META_OUT" ] && echo yes >> "$B/existed"',
        'echo "$WEB0_META_OUT" > "$B/meta_path"',
        'M=""',
        'T=""',
        'PROF="debug"',
        'while [ $# -gt 0 ]; do',
        '  case "$1" in',
        '    --manifest-path) M="$2"; shift 2 ;;',
        '    --target) T="$2"; shift 2 ;;',
        '    --release) PROF="release"; shift ;;',
        '    *) shift ;;',
        '  esac',
        'done',
        'SRC=$(dirname "$M")/src/lib.rs',
        'NORM=$(printf %s "$LIB" | tr "-" "_")',
        'case "$OS" in',
        '  win) FILE="$NORM.dll" ;;',
        '  mac) FILE="lib$NORM.dylib" ;;',
        '  *) FILE="lib$NORM.so" ;;',
        'esac',
        'if [ "$CMD" = "metadata" ]; then',
        '  P=$(cat "$B/profile" 2>/dev/null || echo debug)',
        '  D="$B/target/$P"',
        '  printf \'{"target_directory":"%s/target","packages":[{"manifest_path":"%s","targets":[{"kind":["cdylib"],"name":"%s"}]}]}\\n\' "$B" "$M" "$LIB"',
        '  [ "$MODE" = "nofile" ] && exit 0',
        '  mkdir -p "$D"; echo fake > "$D/$FILE"',
        '  exit 0',
        'fi',
        'echo "$PROF" > "$B/profile"',
        '[ "$MODE" = "slow" ] && sleep 0.3',
        '[ "$MODE" = "fail" ] && exit 3',
        '[ "$MODE" = "nometa" ] && exit 0',
        'if [ "$MODE" = "fresh" ] && [ -f "$B/compiled" ] && [ -z "$(find "$SRC" -newer "$B/compiled" -print 2>/dev/null)" ]; then exit 0; fi',
        'if [ "$MODE" = "echo" ] && [ -f "$B/compiled" ] && [ -z "$(find "$SRC" -newer "$B/compiled" -print 2>/dev/null)" ]; then exit 0; fi',
        'if [ "$MODE" = "noplugin" ]; then',
        '  printf \'struct\\t\\tPoint\\tA point.\\nfield\\t\\tPoint\\tx\\tx\\tf64\\tThe x.\\n\' > "$WEB0_META_OUT"',
        '  exit 0',
        'fi',
        'if [ "$MODE" = "twoplugin" ]; then',
        '  printf \'fn\\tone\\tadd\\ta:u32\\tu32\\tAdds.\\t\\tadd\\nfn\\ttwo\\tsub\\ta:u32\\tu32\\tSubtracts.\\t\\tsub\\n\' > "$WEB0_META_OUT"',
        '  exit 0',
        'fi',
        'if [ "$MODE" = "echo" ]; then',
        '  printf \'fn\\tdemo\\tadd\\ta:u32\\tu32\\t%s\\t\\tadd\\n\' "$(head -1 "$SRC")" > "$WEB0_META_OUT"',
        'else',
        '  printf \'fn\\tdemo\\tadd\\ta:u32,b:u32\\tu32\\tAdds two numbers.\\t\\tadd\\nfn\\tdemo\\tlater\\tms:u32\\tu32\\tWaits.\\tasync\\tlater\\nresource\\tdemo\\tCounter\\t\\t\\nresource\\t\\tCounter\\tCounter\\tA counter.\\nmethod\\tdemo\\tCounter\\tcount\\t&self\\t\\tu32\\tReads the count.\\t\\nconst\\tdemo\\tMODE\\tdemo::MODE\\t\\nstruct\\t\\tPoint\\tA point.\\nfield\\t\\tPoint\\tx\\tx\\tf64\\tThe x.\\n\' > "$WEB0_META_OUT"',
        'fi',
        '[ "$MODE" = "noart" ] && exit 0',
        '[ "$MODE" = "nofile" ] && exit 0',
        'mkdir -p "$B/target"',
        'echo fake > "$B/target/libweb0_demo.dylib"',
        'printf \'{"reason":"compiler-artifact","manifest_path":"%s","target":{"kind":["cdylib"]},"filenames":["%s"]}\\n\' "$M" "$B/target/libweb0_demo.dylib"',
        '[ "$MODE" = "fresh" ] && touch "$B/compiled"',
        '[ "$MODE" = "echo" ] && touch "$B/compiled"',
        'exit 0',
        ''
      ].join('\n')
    )
    await chmod(cargo, 0o755)
    process.env.PATH = bin + ':/usr/bin:/bin'
  },
  run = (...arg_li) => scriptRun('script/pluginBuild.js', ...arg_li),
  ARG_TARGET = ['--target', 'aarch64-apple-darwin'],
  textOf = (path) => readFile(path, 'utf8'),
  // The `cargo build` calls alone: a fallback `cargo metadata` is no build.
  buildN = async (base) =>
    (await textOf(join(base, 'argv')).catch(() => ''))
      .split('\n')
      .filter((line) => line.startsWith('build ')).length,
  sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms)),
  waitFor = async (check) => {
    for (let n = 0; n < 200; ++n) {
      if (await check()) return
      await sleep(10)
    }
    throw new Error('the wait did not settle')
  },
  // A watcher of no file system: the test calls the callbacks itself.
  watchFake = () => {
    const on_change_li = [],
      closed_li = []
    return [
      (path, _is_recursive, on_change) => {
        on_change_li.push(on_change)
        return { close: () => closed_li.push(path) }
      },
      on_change_li,
      closed_li
    ]
  },
  // A client of no process: [the pair of the watch, the starts, the stops].
  clientFake = () => {
    const start_li = [],
      stop_li = [],
      start = (cmd) => {
        const proc = { cmd }
        start_li.push(proc)
        return proc
      },
      stop = async (proc) => stop_li.push(proc)
    return [[start, stop], start_li, stop_li]
  },
  watchPlan = async (dir) => {
    const [code, plan] = planOf([
      [OPT_MANIFEST, dir],
      [OPT_TARGET, 'aarch64-apple-darwin'],
      [OPT_WATCH, true],
      [OPT_CLIENT, 'client']
    ])
    expect(code).toBe(0)
    return plan
  }

const META = [
  'fn\tdemo\tadd\ta:u32,b:u32\tu32\tAdds two numbers.\t\tadd',
  'fn\tdemo\tswap\tp:(u32,String)\t(u32,String)\t\t\tswap',
  'fn\tdemo\tlater\tms:u32\tu32\tWaits.\tasync\tlater',
  'method\tdemo\tCounter\tcount\t&self\t\tu32\tReads the count.\t',
  'method\tdemo\tCounter\tsend\t&self\tmsg:&str,rest:Rest<Value>\t()\tSends.\t',
  'resource\tdemo\tCounter\t\t',
  'resource\t\tCounter\tCounter\tA counter.',
  'const\tdemo\tMODE\tdemo::MODE\t',
  'struct\t\tPoint\tA point.',
  'field\t\tPoint\tx\tx\tf64\tThe x.'
].join('\n')

test('a record parses into the fields of its kind', () => {
  const [
    fn,
    swap,
    later,
    method,
    send,
    resource,
    full,
    constant,
    struct,
    field
  ] = metaParse(META)
  expect(fn[RECORD_KIND]).toBe(KIND_FN)
  expect(fn[FN_RUST_NAME]).toBe('add')
  expect(fn[FN_JS_NAME]).toBe('add')
  expect(fn[FN_ARG_LI]).toEqual([
    ['a', 'u32'],
    ['b', 'u32']
  ])
  expect(fn[FN_RET]).toBe('u32')
  expect(fn[FN_DOC]).toBe('Adds two numbers.')
  expect(fn[FN_FLAG_LI]).toEqual([])
  expect(swap[FN_ARG_LI]).toEqual([['p', '(u32,String)']])
  expect(swap[FN_RET]).toBe('(u32,String)')
  expect(later[FN_RUST_NAME]).toBe('later')
  expect(later[FN_FLAG_LI]).toEqual(['async'])
  expect(method[RECORD_KIND]).toBe(KIND_METHOD)
  expect(method[MT_TYPE]).toBe('Counter')
  expect(method[MT_NAME]).toBe('count')
  expect(method[MT_RECEIVER]).toBe('&self')
  expect(method[MT_ARG_LI]).toEqual([])
  expect(send[MT_ARG_LI]).toEqual([
    ['msg', '&str'],
    ['rest', 'Rest<Value>']
  ])
  expect(resource[RECORD_KIND]).toBe(KIND_RESOURCE)
  expect(resource[RE_TYPE]).toBe('Counter')
  expect(resource[RE_TYPE_NAME]).toBe('')
  expect(full[RE_TYPE_NAME]).toBe('Counter')
  expect(full[RE_DOC]).toBe('A counter.')
  expect(constant[CO_NAME]).toBe('MODE')
  expect(constant[CO_PATH]).toBe('demo::MODE')
  expect(struct[RECORD_KIND]).toBe(KIND_STRUCT)
  expect(field[RECORD_KIND]).toBe(KIND_FIELD)
  expect(field[FI_JS_NAME]).toBe('x')
  expect(field[FI_TY]).toBe('f64')
})

test('an unknown kind and a short line pass through', () => {
  const record_li = metaParse(
    'mystery\tdemo\tx\ty\nfn\tdemo\tadd\n\n# a comment'
  )
  expect(record_li.length).toBe(2)
  expect(record_li[0][RECORD_KIND]).toBe(KIND_OTHER)
  expect(record_li[0][1]).toBe('mystery\tdemo\tx\ty')
  // The fields a short line does not hold are empty, not missing.
  expect(record_li[1][FN_ARG_LI]).toEqual([])
  expect(record_li[1][FN_RET]).toBe('')
  expect(record_li[1][FN_FLAG_LI]).toEqual([])
  expect(record_li[1][FN_JS_NAME]).toBe('')
})

test('a line that ends the CRLF way keeps its flags', () => {
  const [record] = metaParse(
    'fn\tdemo\twait\tms:u32\tu32\tWaits.\tasync\twait\r\n'
  )
  expect(record[FN_FLAG_LI]).toEqual(['async'])
  expect(record[FN_JS_NAME]).toBe('wait')
})

test('arguments split on the commas of the signature alone', () => {
  const [record] = metaParse(
    'fn\tdemo\tf\ta:Vec<(u32,u32)>,b:Option<&str>,c:std::vec::Vec<u8>,d:&mut Counter\t()\t\t\tf'
  )
  expect(record[FN_ARG_LI]).toEqual([
    ['a', 'Vec<(u32,u32)>'],
    ['b', 'Option<&str>'],
    ['c', 'std::vec::Vec<u8>'],
    ['d', '&mut Counter']
  ])
  expect(textSplit('a<b,c>,d', ',')).toEqual(['a<b,c>', 'd'])
})

test('the arrow of a return type closes no generic', () => {
  expect(textSplit('Result<fn() -> u8, E>', ',')).toEqual([
    'Result<fn() -> u8, E>'
  ])
  expect(textSplit('fn() -> u8, E', ',')).toEqual(['fn() -> u8', ' E'])
  expect(splitAt('Result<fn() -> u8, E>', ',')).toBe(-1)
  expect(splitAt('fn() -> u8, E', ',')).toBe(10)
  expect(tySplit('Result<fn() -> u8, E>')).toEqual([
    'Result',
    ['fn() -> u8', ' E']
  ])
  const [record] = metaParse('fn\tdemo\tf\ta:Result<fn() -> u8, E>\t()\t\t\tf')
  expect(record[FN_ARG_LI]).toEqual([['a', 'Result<fn() -> u8, E>']])
})

test('a name alone merges with its signature once', () => {
  const record_li = metaMerge(
    metaParse(
      [
        'fn\tdemo\tadd\t\t\t\t\t',
        'fn\t\tadd\ta:u32,b:u32\tu32\tAdds.\t\tadd',
        'fn\tdemo\tadd\ta:u32,b:u32\tu32\tAdds.\t\tadd',
        'dup\tdemo\tx\ty',
        'dup\tdemo\tx\ty'
      ].join('\n')
    )
  )
  const fn_li = record_li.filter((record) => record[RECORD_KIND] === KIND_FN)
  expect(fn_li.length).toBe(1)
  expect(fn_li[0][FN_ARG_LI]).toEqual([
    ['a', 'u32'],
    ['b', 'u32']
  ])
  expect(
    record_li.filter((record) => record[RECORD_KIND] === KIND_OTHER).length
  ).toBe(1)
})

test('a name alone merges with the signature of a function renamed in JS', () => {
  const record_li = metaMerge(
    metaParse(
      [
        'fn\tdemo\tgreet\t\t\t\t\t',
        'fn\t\tgreet\tname:&str\tString\tGreets.\t\thello'
      ].join('\n')
    )
  )
  expect(record_li.length).toBe(1)
  expect(record_li[0][FN_RUST_NAME]).toBe('greet')
  expect(record_li[0][FN_JS_NAME]).toBe('hello')
  expect(record_li[0][FN_DOC]).toBe('Greets.')
  const text = docText(metaPlugin(record_li, 'demo'), 'demo', 'demo')
  expect(text).toContain('export function hello(name) {}')
  expect(text).not.toContain('export function greet')
})

test('the records of no plugin join the one plugin of the file', () => {
  const record_li = metaMerge(metaParse(META)),
    plugin_li = metaPluginLi(record_li)
  expect(plugin_li).toEqual(['demo'])
  const fn = metaPlugin(record_li, 'demo').find(
    (record) =>
      record[RECORD_KIND] === KIND_FN && record[FN_RUST_NAME] === 'add'
  )
  expect(fn[FN_ARG_LI].length).toBe(2)
  const resource = metaPlugin(record_li, 'demo').find(
    (record) => record[RECORD_KIND] === KIND_RESOURCE
  )
  expect(resource[RE_TYPE_NAME]).toBe('Counter')
  expect(resource[RE_DOC]).toBe('A counter.')
})

test('with several plugins a name alone finds its plugin by name', () => {
  const record_li = metaMerge(
    metaParse(
      [
        'fn\tone\tadd\t\t\t\t\t',
        'fn\ttwo\tsub\t\t\t\t\t',
        'fn\t\tadd\ta:u32\tu32\tAdds.\t\tadd',
        'fn\t\tother\t\t\t\t\tother'
      ].join('\n')
    )
  )
  const fn = record_li.find(
    (record) =>
      record[RECORD_KIND] === KIND_FN && record[FN_RUST_NAME] === 'add'
  )
  expect(fn[1]).toBe('one')
  expect(fn[FN_ARG_LI]).toEqual([['a', 'u32']])
  const other = record_li.find(
    (record) =>
      record[RECORD_KIND] === KIND_FN && record[FN_RUST_NAME] === 'other'
  )
  expect(other[1]).toBe('')
})

test('a Rust type maps to the type of the page', () => {
  const case_li = [
    ['bool', 'boolean'],
    ['u8', 'number'],
    ['i64', 'number|bigint'],
    ['u128', 'number|bigint'],
    ['f64', 'number'],
    ['String', 'string'],
    ['&str', 'string'],
    ["&'a str", 'string'],
    ['std::string::String', 'string'],
    ['Vec<u32>', 'number[]'],
    ['Vec<(u32,u32)>', '[number, number][]'],
    ['Option<f64>', 'number|undefined'],
    ['Option<Vec<u32>>', 'number[]|undefined'],
    ['(u32,String)', '[number, string]'],
    ['()', 'void'],
    ["Buf<'_>", 'Uint8Array'],
    ['MutBuf', 'Uint8Array'],
    ['OwnedBuf', 'Uint8Array'],
    ['PinnedBuf', 'Uint8Array'],
    ['Own<Counter>', 'Counter'],
    ['Take<Counter>', 'Counter'],
    ['Ref<Counter>', 'Counter'],
    ["Ref<'a, Counter>", 'Counter'],
    ['RefMut<Counter>', 'Counter'],
    ['Js<Value>', '*'],
    ["JsFunction<'_>", 'Function'],
    ['JsFn', 'Function'],
    ['JsChannel', 'Function'],
    ['Value', '*'],
    ['Rest<Value>', '*'],
    ['&Counter', 'Counter'],
    ['&mut Counter', 'Counter'],
    ['&mutCounter', 'Counter'],
    ['Point', 'Point']
  ]
  for (const [rust, js] of case_li) expect(tyJs(rust)).toBe(js)
  expect(tySplit('Vec<(u32,u32)>')).toEqual(['Vec', ['(u32,u32)']])
})

test('the JSDoc stub of a plugin names its functions and types', () => {
  const record_li = metaMerge(metaParse(META)),
    text = docText(metaPlugin(record_li, 'demo'), 'demo', 'demo')
  expect(text).toContain('The module `web0:demo` of the plugin `demo`')
  expect(text).toContain('@typedef {Object} Point')
  expect(text).toContain('@property {number} x - The x.')
  expect(text).toContain('@typedef {Object} Counter')
  expect(text).toContain(
    '@property {function(): number} count - Reads the count.'
  )
  expect(text).toContain(
    '@property {function(string, ...*): void} send - Sends.'
  )
  expect(text).toContain(
    '@param {number} a\n * @param {number} b\n * @returns {number}'
  )
  expect(text).toContain('export async function later(ms) {}')
  expect(text).toContain('@returns {Promise<number>}')
  expect(text).toContain('@type {number}\n */\nexport const MODE = 0;')
  expect(text).toContain(
    'The values of the constants are not known at build time.'
  )
})

test('a doc that closes a comment is escaped, a rest takes the tail', () => {
  const record_li = metaMerge(
    metaParse(
      [
        'fn\tdemo\tlog\tmsg:&str,rest:Rest<Value>\t()\tEnds */ here.\t\tlog',
        'fn\tdemo\tnone\t\t\t\t\t',
        'fn\tdemo\tquiet\t\tnope\t\t\tquiet'
      ].join('\n')
    )
  )
  const text = docText(metaPlugin(record_li, 'demo'), 'demo', 'demo')
  expect(text).toContain('Ends *\\/ here.')
  expect(text).toContain('export function log(msg, ...rest) {}')
  expect(text).toContain('@param {...*} rest')
  expect(text).toContain('@param {...*} arg_li')
  expect(text).toContain('export function none(...arg_li) {}')
  expect(text).toContain('export function quiet() {}')
})

test('the artifact is named as PluginHost::PathOf looks for it', () => {
  expect(artName('demo', 'mac')).toBe('libweb0_demo.dylib')
  expect(artName('demo', 'linux')).toBe('libweb0_demo.so')
  expect(artName('demo', 'android')).toBe('libweb0_demo.so')
  expect(artName('demo', 'win')).toBe('web0_demo.dll')
  expect(artOs('aarch64-apple-darwin')).toBe('mac')
  expect(artOs('aarch64-apple-ios-sim')).toBe('mac')
  expect(artOs('x86_64-unknown-linux-gnu')).toBe('linux')
  expect(artOs('aarch64-linux-android')).toBe('android')
  expect(artOs('x86_64-pc-windows-msvc')).toBe('win')
  expect(artOs('wasm32-unknown-unknown')).toBe('')
  expect(pluginDirOf('/out', 'demo')).toBe('/out/plugin/demo')
  // An output that is already the directory of the plugin stays it.
  expect(pluginDirOf('/out/plugin/demo', 'demo')).toBe('/out/plugin/demo')
  // A directory named `plugin` above a module of the same name is no plugin
  // directory: the segments alone decide.
  expect(pluginDirOf('/out/my-plugin/demo', 'demo')).toBe(
    '/out/my-plugin/demo/plugin/demo'
  )
})

test('the command line of cargo carries the target and the profile', () => {
  const plan = []
  plan[PLAN_MANIFEST] = '/p/Cargo.toml'
  plan[PLAN_TARGET] = ''
  plan[PLAN_RELEASE] = false
  expect(cargoArgv(plan)).toEqual([
    'cargo',
    'build',
    '--manifest-path',
    '/p/Cargo.toml',
    '--message-format=json'
  ])
  plan[PLAN_TARGET] = 'aarch64-apple-darwin'
  plan[PLAN_RELEASE] = true
  expect(cargoArgv(plan)).toEqual([
    'cargo',
    'build',
    '--manifest-path',
    '/p/Cargo.toml',
    '--target',
    'aarch64-apple-darwin',
    '--release',
    '--message-format=json'
  ])
})

test('a build copies the library and writes the JSDoc', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'ok')
  const [code, out] = await run('--manifest-path', dir, ...ARG_TARGET)
  expect(code).toBe(0)
  expect(out).toContain('plugin demo (web0:demo)')
  const art = join(dir, 'out', 'plugin', 'demo', 'libweb0_demo.dylib')
  expect(await textOf(art)).toBe('fake\n')
  const doc = await textOf(join(dir, 'out', 'plugin', 'demo', 'web0.demo.js'))
  expect(doc).toContain('export function add(a, b) {}')
  // The records of the last build are gone before cargo runs.
  expect(await textOf(join(base, 'existed')).catch(() => '')).toBe('')
  expect(await textOf(join(base, 'argv'))).toContain('--message-format=json')
})

test('a build caches the records and a source change refreshes them', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'echo')
  await writeFile(join(dir, 'src', 'lib.rs'), '// first version\n')
  const doc_path = join(dir, 'out', 'plugin', 'demo', 'web0.demo.js'),
    cache = join(dir, 'target', 'web0-meta', 'proj.txt')
  expect((await run('--manifest-path', dir, ...ARG_TARGET))[0]).toBe(0)
  expect(await textOf(doc_path)).toContain('first version')
  // Cargo re-expands no macro of unchanged sources: the cache answers, one
  // build runs, and the sources keep their time.
  const src_before = (await stat(join(dir, 'src', 'lib.rs'))).mtimeMs,
    cache_text = await textOf(cache)
  expect((await run('--manifest-path', dir, ...ARG_TARGET))[0]).toBe(0)
  expect(await buildN(base)).toBe(2)
  expect(await textOf(doc_path)).toContain('first version')
  expect((await stat(join(dir, 'src', 'lib.rs'))).mtimeMs).toBe(src_before)
  expect(await textOf(cache)).toBe(cache_text)
  // A source the fingerprint no longer covers makes the macros write again.
  await writeFile(join(dir, 'src', 'lib.rs'), '// second version\n')
  expect((await run('--manifest-path', dir, ...ARG_TARGET))[0]).toBe(0)
  expect(await buildN(base)).toBe(3)
  expect(await textOf(doc_path)).toContain('second version')
})

test('the metadata cache stays under the target directory of the crate', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'ok')
  await run('--manifest-path', dir, ...ARG_TARGET)
  const meta_path = (await textOf(join(base, 'meta_path'))).trim()
  expect(isAbsolute(meta_path)).toBe(true)
  expect(meta_path).toBe(join(dir, 'target', 'web0-meta', 'proj.txt'))
  expect(await textOf(meta_path)).toContain('Adds two numbers.')
  expect(existsSync(meta_path + '.fp')).toBe(true)
})

test('a dry run prints the command line and runs no cargo', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'ok')
  const [code, out] = await run(
    '--manifest-path',
    dir,
    '--module',
    'demo',
    ...ARG_TARGET,
    '--dry-run'
  )
  expect(code).toBe(0)
  expect(out.split('\n').slice(0, 3)).toEqual([
    'cargo: cargo build --manifest-path ' +
      join(dir, 'Cargo.toml') +
      ' --target aarch64-apple-darwin --message-format=json',
    'plugin: ' + join(dir, 'out', 'plugin', 'demo', 'libweb0_demo.dylib'),
    'js-doc: ' + join(dir, 'out', 'plugin', 'demo', 'web0.demo.js')
  ])
  expect(await textOf(join(base, 'argv')).catch(() => '')).toBe('')
})

test('a failing cargo is its exit code and its text', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'fail')
  const [code, out] = await run('--manifest-path', dir, ...ARG_TARGET)
  expect(code).toBe(3)
  expect(out).toContain('cargo exited with 3')
})

test('cargo on no PATH is a build failure, not a crash', async () => {
  const [base, dir] = await projMake()
  await mkdir(join(base, 'empty'))
  process.env.PATH = join(base, 'empty')
  const [code, out] = await run('--manifest-path', dir, ...ARG_TARGET)
  expect(code).toBe(3)
  expect(out).toContain('cargo')
})

test('no record of a macro is a metadata failure without a second build', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'nometa')
  const before = (await stat(join(dir, 'src', 'lib.rs'))).mtimeMs
  const [code, out] = await run('--manifest-path', dir, ...ARG_TARGET)
  expect(code).toBe(4)
  expect(out).toContain('the macros wrote no record')
  // One build, and the sources keep the time the user gave them.
  expect(await buildN(base)).toBe(1)
  expect((await stat(join(dir, 'src', 'lib.rs'))).mtimeMs).toBe(before)
})

test('metadata that names no plugin is a metadata failure', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'noplugin')
  const [code, out] = await run('--manifest-path', dir, ...ARG_TARGET)
  expect(code).toBe(4)
  expect(out).toContain('the metadata names no plugin')
})

test('metadata that names two plugins is a metadata failure', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'twoplugin')
  const [code, out] = await run('--manifest-path', dir, ...ARG_TARGET)
  expect(code).toBe(4)
  expect(out).toContain(
    'the metadata names one, two: one crate holds one plugin'
  )
})

test('the artifact line is skimmed out of a cargo output with a long message', () => {
  const line = (reason, file) =>
      '{"reason":"' +
      reason +
      '","manifest_path":"/p/Cargo.toml","target":{"kind":["cdylib"]},"filenames":["' +
      file +
      '"]}',
    // A rendered diagnostic of rustc can be very long: the lines are skimmed
    // for the reason before they are parsed, and the parse result stays.
    big = JSON.stringify({
      reason: 'compiler-message',
      message: { rendered: 'warning: ' + 'x'.repeat(200000) }
    })
  expect(
    artifactOf(
      [big, line('compiler-artifact', '/t/debug/libweb0_demo.dylib')].join(
        '\n'
      ),
      '/p/Cargo.toml'
    )
  ).toBe('/t/debug/libweb0_demo.dylib')
  // A line that names the reason but is no JSON is skipped all the same.
  expect(
    artifactOf(
      [
        '{"reason":"compiler-artifact"',
        line('compiler-artifact', '/t/lib.so')
      ].join('\n'),
      '/p/Cargo.toml'
    )
  ).toBe('/t/lib.so')
})

test('a build without a compiler-artifact line falls back to cargo metadata', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'noart')
  const [code, out] = await run('--manifest-path', dir, ...ARG_TARGET)
  expect(code).toBe(0)
  expect(out).toContain(
    'artifact: ' + join(dir, 'out', 'plugin', 'demo', 'libweb0_demo.dylib')
  )
  expect(
    await textOf(join(dir, 'out', 'plugin', 'demo', 'libweb0_demo.dylib'))
  ).toBe('fake\n')
  expect(await textOf(join(base, 'argv'))).toContain(
    'metadata --no-deps --format-version 1 --manifest-path ' +
      join(dir, 'Cargo.toml')
  )
})

test('the fallback finds a release build of a hyphenated package', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'noart', 'web0-plugin-demo', 'mac')
  const [code, out] = await run(
    '--manifest-path',
    dir,
    ...ARG_TARGET,
    '--release'
  )
  expect(code).toBe(0)
  expect(out).toContain(
    'artifact: ' + join(dir, 'out', 'plugin', 'demo', 'libweb0_demo.dylib')
  )
})

test('the fallback names the library of Windows without lib', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'noart', 'web0-plugin-demo', 'win')
  const [code] = await run(
    '--manifest-path',
    dir,
    '--target',
    'x86_64-pc-windows-msvc'
  )
  expect(code).toBe(0)
  expect(
    await textOf(join(dir, 'out', 'plugin', 'demo', 'web0_demo.dll'))
  ).toBe('fake\n')
})

test('a build without the library is an artifact failure', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'nofile')
  const [code, out] = await run('--manifest-path', dir, ...ARG_TARGET)
  expect(code).toBe(5)
  expect(out).toContain('no cdylib')
})

test('a build that cannot write its JSDoc is an I/O failure', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'ok')
  await writeFile(join(dir, 'block'), 'x')
  const [code] = await run(
    '--manifest-path',
    dir,
    '--js-doc',
    join(dir, 'block', 'web0.demo.js'),
    ...ARG_TARGET
  )
  expect(code).toBe(6)
})

test('--module renames the library and the module of the page', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'ok')
  const [code] = await run(
    '--manifest-path',
    dir,
    '--module',
    'win',
    ...ARG_TARGET
  )
  expect(code).toBe(0)
  const dir_win = join(dir, 'out', 'plugin', 'win')
  expect(await textOf(join(dir_win, 'libweb0_win.dylib'))).toBe('fake\n')
  expect(await textOf(join(dir_win, 'web0.win.js'))).toContain(
    'The module `web0:win` of the plugin `demo`'
  )
})

test('--no-copy writes the JSDoc alone', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'ok')
  const [code] = await run('--manifest-path', dir, ...ARG_TARGET, '--no-copy')
  expect(code).toBe(0)
  const dir_demo = join(dir, 'out', 'plugin', 'demo')
  expect(await textOf(join(dir_demo, 'web0.demo.js'))).toContain(
    'export function add'
  )
  expect(
    await textOf(join(dir_demo, 'libweb0_demo.dylib')).catch(() => '')
  ).toBe('')
})

test('the options before a build are checked', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'ok')
  expect((await run('--manifest-path', dir, '--target', 'nope'))[0]).toBe(2)
  expect((await run('--manifest-path', dir, '--target', ''))[0]).toBe(2)
  expect((await run('--manifest-path', dir, '--module', 'Window'))[0]).toBe(1)
  expect((await run('--manifest-path', dir, '--client', 'x'))[0]).toBe(1)
  expect((await run('--manifest-path', dir, '--bogus'))[0]).toBe(1)
  expect((await run('--manifest-path', join(base, 'nope')))[0]).toBe(1)
})

test('a watch ignores the output of cargo and the editor files', () => {
  expect(watchIgnore('src/lib.rs')).toBe(false)
  expect(watchIgnore('src/target/x.rs')).toBe(true)
  expect(watchIgnore('src/.git/x')).toBe(true)
  expect(watchIgnore('src/lib.rs~')).toBe(true)
  expect(watchIgnore('src/.lib.rs.swp')).toBe(true)
  expect(watchIgnore('src/x.tmp')).toBe(true)
})

test('a debounce runs once, and once more for a build in flight', async () => {
  const timer_li = [],
    timer = [
      (cb) => {
        timer_li.push(cb)
        return timer_li.length
      },
      () => {}
    ],
    run_li = []
  let release = null
  const loop = buildLoop(
      () =>
        new Promise((resolve) => {
          run_li.push(resolve)
          release = resolve
        }),
      150,
      timer
    ),
    trigger = loop[LOOP_TRIGGER],
    stop = loop[LOOP_STOP]
  trigger()
  trigger()
  // The second trigger resets the one timer: nothing runs before it fires.
  expect(run_li.length).toBe(0)
  expect(timer_li.length).toBe(2)
  timer_li[1]()
  expect(run_li.length).toBe(1)
  // Three triggers during the build are one more round, not three.
  trigger()
  trigger()
  trigger()
  release()
  await new Promise((resolve) => setTimeout(resolve, 0))
  expect(run_li.length).toBe(2)
  release()
  stop()
})

test('a watch rebuilds on a change and restarts the client', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'ok')
  const plan = await watchPlan(dir),
    [watch_of, on_change_li, closed_li] = watchFake(),
    [[start, stop], start_li, stop_li] = clientFake(),
    run_p = watchRun(plan, watch_of, [start, stop])
  await waitFor(() => start_li.length === 1)
  on_change_li[0]('lib.rs')
  await waitFor(() => start_li.length === 2)
  expect(stop_li).toEqual([null, start_li[0]])
  process.emit('SIGINT')
  await run_p
  // The signal stops the client of the last build.
  expect(stop_li.at(-1)).toBe(start_li[1])
  expect(closed_li).toEqual([plan[PLAN_SRC], plan[PLAN_MANIFEST]])
})

test('a build the signal interrupts starts no client', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'slow')
  const plan = await watchPlan(dir),
    [watch_of, , closed_li] = watchFake(),
    [[start, stop], start_li, stop_li] = clientFake(),
    run_p = watchRun(plan, watch_of, [start, stop])
  await sleep(60)
  process.emit('SIGINT')
  await run_p
  expect(start_li).toEqual([])
  expect(stop_li.every((proc) => proc === null)).toBe(true)
  expect(closed_li.length).toBe(2)
})

test('a watch rebuilds on a source change and reuses the cache without one', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'fresh')
  expect((await run('--manifest-path', dir, ...ARG_TARGET))[0]).toBe(0)
  const plan = await watchPlan(dir),
    [watch_of, on_change_li] = watchFake(),
    [[start, stop], start_li] = clientFake(),
    run_p = watchRun(plan, watch_of, [start, stop])
  await waitFor(() => start_li.length === 1)
  const cached = await buildN(base)
  // A source change is the event of the user and runs one more build.
  await writeFile(join(dir, 'src', 'lib.rs'), '// changed\n')
  on_change_li[0]('lib.rs')
  await waitFor(async () => (await buildN(base)) === cached + 1)
  process.emit('SIGINT')
  await run_p
})

test('a build without records leaves the sources alone', async () => {
  const [base, dir] = await projMake()
  await stubMake(base, 'nometa')
  const before = (await stat(join(dir, 'src', 'lib.rs'))).mtimeMs
  const plan = await watchPlan(dir),
    [watch_of] = watchFake(),
    [[start, stop], start_li] = clientFake(),
    run_p = watchRun(plan, watch_of, [start, stop])
  await waitFor(async () => (await buildN(base)) === 1)
  await sleep(100)
  expect(await buildN(base)).toBe(1)
  expect(start_li).toEqual([])
  expect((await stat(join(dir, 'src', 'lib.rs'))).mtimeMs).toBe(before)
  process.emit('SIGINT')
  await run_p
})

test('the plan of a build resolves the paths of the manifest', async () => {
  const [, dir] = await projMake(),
    [code, plan] = planOf([
      [OPT_MANIFEST, dir],
      [OPT_OUT, join(dir, 'out')],
      [OPT_TARGET, 'aarch64-apple-darwin']
    ])
  expect(code).toBe(0)
  expect(plan[PLAN_MANIFEST]).toBe(join(dir, 'Cargo.toml'))
  expect(plan[PLAN_TARGET]).toBe('aarch64-apple-darwin')
  expect(plan[PLAN_OUT]).toBe(join(dir, 'out'))
})
