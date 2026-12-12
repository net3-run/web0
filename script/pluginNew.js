#!/usr/bin/env -S bun
// Makes a plugin project from `template/plugin`: the crate, the entry script
// of the client and a page that imports the module of the plugin (0309).

import { resolve } from 'node:path'
import { argTake, errExit, optOf } from '../lib/arg.js'
import { ERR_IO, OPT_FORCE, SPEC, USAGE, pluginMake } from './lib/pluginNew.js'

if (import.meta.main) {
  const [opt_li, positional_li] = argTake(SPEC, USAGE, 1),
    name = positional_li[0] ?? '',
    dir = resolve(name),
    force = optOf(opt_li, OPT_FORCE, false) === true
  try {
    const [code, out] = await pluginMake(name, dir, force)
    if (code !== 0) errExit(code, out)
    console.log('created ' + name + ' in ' + dir)
    console.log(
      'build: bun ' +
        resolve(import.meta.dirname, 'pluginBuild.js') +
        ' --manifest-path ' +
        dir
    )
  } catch (err) {
    errExit(ERR_IO, err.message)
  }
}
