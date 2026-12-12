// The page of the plugin: the module `web0:__NAME__` is the library built by
// `script/pluginBuild.js`.

import { add, midpoint } from 'web0:__NAME__'

const sum = add(2, 3),
  mid = midpoint({ x: 0, y: 0 }, { x: 10, y: 4 })

document.querySelector('#app').textContent =
  '__NAME__: add(2, 3) = ' + sum + ', midpoint = (' + mid.x + ', ' + mid.y + ')'
