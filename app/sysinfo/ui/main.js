import { panelInit, panelUpdate } from './panel.js'
import source from './source.js'

const PERIOD_MS = 1000,
  foot = document.querySelector('.foot')

panelInit(source)
// The first round is pulled in one call; the rounds after are pushed.
panelUpdate(source.all())
source.watch('all', PERIOD_MS, panelUpdate)

foot.textContent = source.is_fake
  ? '假数据源：这一页开在普通浏览器里，没有 web0:sysinfo 插件'
  : '数据来自 web0:sysinfo 插件，每秒刷新'
