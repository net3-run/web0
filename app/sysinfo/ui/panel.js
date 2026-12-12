// The panel: a skeleton built once, then updated in place on every round.
// The lists that come and go, the disks and the interfaces, are keyed by name.

import {
  fmtBytes,
  fmtDur,
  fmtPct,
  fmtRate,
  fmtTemp,
  fmtUptime
} from './format.js'

const HISTORY_LEN = 60,
  PROC_ROW_MAX = 200,
  // What stands in the place of a list the platform does not give.
  ABSENT = '此平台不提供',
  // A column of the process table: its key, its label, and its cell.
  PROC_COL_LI = [
    ['pid', 'PID', (proc) => ['', String(proc.pid)]],
    ['name', '名称', (proc) => ['l', proc.name]],
    ['cpu', 'CPU', (proc) => ['', fmtPct(proc.cpu)]],
    ['memory', '内存', (proc) => ['', fmtBytes(proc.memory)]],
    ['status', '状态', (proc) => ['l', proc.status]],
    ['run_time', '时长', (proc) => ['', fmtDur(proc.run_time)]]
  ],
  // A line of the detail of a process: its name and its value.
  DETAIL_LI = [
    ['状态', (detail) => detail.status],
    ['内存', (detail) => fmtBytes(detail.memory)],
    ['虚拟内存', (detail) => fmtBytes(detail.virtual_memory)],
    [
      '读写',
      (detail) =>
        '↓ ' + fmtRate(detail.read_rate) + '  ↑ ' + fmtRate(detail.write_rate)
    ],
    [
      '父进程',
      (detail) => (detail.parent_pid == null ? '—' : String(detail.parent_pid))
    ],
    [
      '启动于',
      (detail) =>
        detail.start_time
          ? new Date(detail.start_time * 1000).toLocaleString()
          : '—'
    ],
    ['累计处理器时间', (detail) => fmtDur(detail.accumulated_cpu_time)],
    ['程序', (detail) => detail.exe || '—'],
    ['目录', (detail) => detail.cwd || '—'],
    ['命令行', (detail) => detail.cmd || '—']
  ],
  // The colour of a share: fine, to watch, too much.
  level = (share) => (share > 0.9 ? 'hot' : share > 0.7 ? 'warn' : 'ok'),
  shareOf = (used, total) => (total ? used / total : 0),
  // An element out of attributes and children: `text` is its text, `on*` a
  // listener.
  h = (tag, attr = {}, ...child_li) => {
    const el = document.createElement(tag)
    for (const [key, value] of Object.entries(attr)) {
      if (key === 'class') el.className = value
      else if (key === 'text') el.textContent = value
      else if (key.startsWith('on')) el.addEventListener(key.slice(2), value)
      else el.setAttribute(key, value)
    }
    for (const child of child_li) if (child != null) el.append(child)
    return el
  },
  // One child of `box` per key, in the order of the keys; a key that is new
  // gets an element from `make`.
  keyed = (box, key_li, make) => {
    const now_li = [...box.children].map((el) => el.dataset.key)
    if (now_li.join('\n') !== key_li.join('\n'))
      box.replaceChildren(...key_li.map((key) => make(key)))
    return [...box.children]
  },
  // A line of a list: a name on the left, a value on the right, a bar under.
  line = (key) =>
    h(
      'div',
      { class: 'row', 'data-key': key },
      h('span', { class: 'name' }),
      h('span', { class: 'num' }),
      h('div', { class: 'bar' })
    ),
  // Fills a line in; the fill of its bar is kept, only class and width move.
  lineSet = (el, name, num, share) => {
    const [name_el, num_el, bar_el] = el.children
    name_el.textContent = name
    num_el.textContent = num
    if (share == null) return bar_el.replaceChildren()
    const fill = bar_el.firstChild ?? bar_el.appendChild(h('i'))
    fill.className = level(share)
    fill.style.width = (Math.min(share, 1) * 100).toFixed(1) + '%'
  },
  // The last values as a line over a soft fill, drawn at the density of the
  // screen, so it is crisp on a Retina display.
  sparkDraw = (canvas, value_li, max) => {
    const ratio = window.devicePixelRatio || 1,
      w = canvas.clientWidth,
      hgt = canvas.clientHeight,
      li = value_li.slice(-HISTORY_LEN)
    if (w === 0 || hgt === 0 || li.length === 0) return
    canvas.width = Math.round(w * ratio)
    canvas.height = Math.round(hgt * ratio)
    const ctx = canvas.getContext('2d'),
      x = (idx) => w - (li.length - 1 - idx) * (w / (HISTORY_LEN - 1)),
      y = (value) => hgt - 2 - (Math.min(value, max) / max) * (hgt - 4)
    ctx.setTransform(ratio, 0, 0, ratio, 0, 0)
    ctx.beginPath()
    ctx.moveTo(x(0), hgt)
    li.forEach((value, idx) => ctx.lineTo(x(idx), y(value)))
    ctx.lineTo(x(li.length - 1), hgt)
    ctx.closePath()
    const fill = ctx.createLinearGradient(0, 0, 0, hgt)
    fill.addColorStop(0, 'rgba(76,154,255,0.32)')
    fill.addColorStop(1, 'rgba(76,154,255,0)')
    ctx.fillStyle = fill
    ctx.fill()
    ctx.beginPath()
    li.forEach((value, idx) =>
      idx ? ctx.lineTo(x(idx), y(value)) : ctx.moveTo(x(idx), y(value))
    )
    ctx.strokeStyle = '#4c9aff'
    ctx.lineWidth = 1.5
    ctx.stroke()
  }

let source,
  proc_sort_by = 'memory',
  proc_text = '',
  // The process whose detail is open.
  detail_pid,
  // The names of the lists the platform does not give.
  absent,
  info,
  dom

const headRender = () => {
    const text_li = [
      info.host_name,
      info.name + ' ' + info.os_version + ' · ' + info.arch,
      info.cpu + ' · ' + info.core_count + ' 核',
      '已开机 ' + fmtUptime(Date.now() / 1000 - info.boot_time)
    ]
    dom.head_li.forEach((el, idx) => (el.textContent = text_li[idx]))
  },
  cpuRender = ({ cpu_li, cpu, load }) => {
    // The plugin hands the shares over as the bytes of floats, the fake as a
    // Float32Array, a watch push as an array: all read as shares here.
    const core_li = [...new Float32Array(cpu_li.buffer ?? cpu_li)]
    dom.cpu.history_li.push(cpu)
    if (dom.cpu.history_li.length > HISTORY_LEN) dom.cpu.history_li.shift()
    dom.cpu.value.textContent = fmtPct(cpu)
    dom.cpu.load.textContent =
      '负载 ' + load.map((v) => v.toFixed(2)).join(' · ')
    // Windows has no load average: the line says nothing there.
    dom.cpu.load.parentElement.hidden = !load.some(Boolean)
    sparkDraw(dom.cpu.canvas, dom.cpu.history_li, 1)
    keyed(
      dom.cpu.cores,
      core_li.map((_, idx) => String(idx)),
      (key) => h('div', { class: 'core', 'data-key': key }, h('i'))
    ).forEach((el, idx) => {
      const share = core_li[idx]
      el.firstChild.className = level(share)
      el.firstChild.style.height = (Math.min(share, 1) * 100).toFixed(1) + '%'
      el.title = '核 ' + idx + ' · ' + fmtPct(share)
    })
  },
  // The list `name`, a line per row keyed by `keyOf`, unless the platform
  // leaves the list out: its place then says so, from the first round on.
  listRender = (box, name, row_li, keyOf, set) => {
    if (absent.has(name)) return
    keyed(box, row_li.map(keyOf), line).forEach((el, idx) =>
      set(el, row_li[idx])
    )
  },
  memoryRender = ({ memory, swap, disk_li }) => {
    // The memory, the swap, then every disk, each as what is used of a total.
    listRender(
      dom.memory.box,
      'memory',
      [
        { key: 'memory', name: '内存', ...memory, kind: '' },
        { key: 'swap', name: '交换', ...swap, kind: '' },
        ...disk_li.map((disk) => ({
          key: disk.mount,
          name:
            disk.mount +
            ' · ' +
            fmtBytes(disk.total - disk.available) +
            ' / ' +
            fmtBytes(disk.total),
          total: disk.total,
          used: disk.total - disk.available,
          kind:
            disk.kind +
            (disk.read_rate || disk.write_rate
              ? '  ↓ ' +
                fmtRate(disk.read_rate) +
                '  ↑ ' +
                fmtRate(disk.write_rate)
              : '')
        }))
      ],
      (row) => row.key,
      (el, row) =>
        lineSet(
          el,
          row.name,
          row.kind || fmtBytes(row.used) + ' / ' + fmtBytes(row.total),
          shareOf(row.used, row.total)
        )
    )
  },
  netRender = ({ net_li, temperature_li, fan_li }) => {
    listRender(
      dom.net.box,
      'net_li',
      net_li,
      (net) => net.name,
      (el, net) =>
        lineSet(
          el,
          net.name,
          '↓ ' + fmtRate(net.recv_rate) + '  ↑ ' + fmtRate(net.send_rate),
          null
        )
    )
    listRender(
      dom.net.temp,
      'temperature_li',
      temperature_li,
      (temp) => temp.label,
      (el, temp) =>
        lineSet(
          el,
          temp.label,
          fmtTemp(temp.temperature),
          temp.max ? (temp.temperature ?? 0) / temp.max : null
        )
    )
    listRender(
      dom.net.fan,
      'fan_li',
      fan_li,
      (fan) => fan.label,
      (el, fan) => lineSet(el, fan.label, fan.rpm + ' rpm', null)
    )
  },
  // The table: rows kept by pid and updated in place, in the order of the
  // sort; what the filter leaves out goes, what stays keeps its listener.
  procRender = () => {
    if (absent.has('process_li')) return
    const row_li = source
        .process_li(proc_sort_by, proc_text)
        .slice(0, PROC_ROW_MAX),
      by_pid = new Map(
        [...dom.proc.body.children].map((tr) => [tr.dataset.pid, tr])
      )
    dom.proc.body.replaceChildren(
      ...row_li.map((proc) => {
        const tr =
          by_pid.get(String(proc.pid)) ??
          h(
            'tr',
            { 'data-pid': proc.pid, onclick: () => detailOpen(proc.pid) },
            ...PROC_COL_LI.map(() => h('td'))
          )
        PROC_COL_LI.forEach(([, , cell], idx) => {
          const [cls, text] = cell(proc),
            td = tr.children[idx]
          if (td.className !== cls) td.className = cls
          if (td.textContent !== text) td.textContent = text
        })
        tr.classList.toggle('on', proc.pid === detail_pid)
        return tr
      })
    )
    for (const th of dom.proc.head_li)
      th.classList.toggle('on', th.dataset.col === proc_sort_by)
  },
  // The detail of a process, in a box over the page. It follows the rounds
  // while it is open, and closes when the process is gone.
  detailRender = () => {
    const detail = source.process_detail(detail_pid)
    if (!detail) return detailClose()
    dom.detail.title.textContent = '进程 ' + detail.pid + ' · ' + detail.name
    dom.detail.body.replaceChildren(
      ...DETAIL_LI.map(([name, get]) =>
        h(
          'div',
          { class: 'detail-row' },
          h('span', { class: 'name', text: name }),
          h('span', { class: 'val', text: get(detail) })
        )
      )
    )
  },
  detailOpen = (pid) => {
    detail_pid = pid
    for (const row of dom.proc.body.children)
      row.classList.toggle('on', row.dataset.pid === String(pid))
    detailRender()
    if (detail_pid != null) dom.detail.box.hidden = false
  },
  detailClose = () => {
    detail_pid = null
    dom.detail.box.hidden = true
    for (const row of dom.proc.body.children) row.classList.remove('on')
  },
  panelInit = (src) => {
    source = src
    // Both are read once: what the platform gives does not change.
    absent = new Set(source.unavailable_li())
    info = source.info()
    const $ = (sel) => document.querySelector(sel),
      head = $('.head')
    head.replaceChildren(
      h('strong', { text: '系统信息' }),
      h('span', { class: 'host' }),
      h('span', { class: 'sys' }),
      h('span', { class: 'grow' }),
      h('span', { class: 'cpu' }),
      h('span', { class: 'up' })
    )
    dom = {
      head_li: [...head.querySelectorAll('span:not(.grow)')],
      cpu: { history_li: [] }
    }

    const cpu = $('#cpu')
    cpu.append(
      h('h2', {}, '处理器 ', h('b', { class: 'value' })),
      h('canvas'),
      h('div', { class: 'cores' }),
      h(
        'div',
        { class: 'row' },
        h('span', { class: 'name' }),
        h('span', { class: 'num load' })
      )
    )
    Object.assign(dom.cpu, {
      value: cpu.querySelector('.value'),
      canvas: cpu.querySelector('canvas'),
      cores: cpu.querySelector('.cores'),
      load: cpu.querySelector('.load')
    })

    const memory = $('#memory')
    memory.append(
      h('h2', {}, '内存与磁盘'),
      h('div', { class: 'box', 'data-list': 'memory' })
    )
    dom.memory = { box: memory.querySelector('.box') }

    const net = $('#net')
    net.append(
      h('h2', {}, '网络'),
      h('div', { class: 'box net', 'data-list': 'net_li' }),
      h('h2', {}, '温度'),
      h('div', { class: 'temp', 'data-list': 'temperature_li' }),
      h('h2', {}, '风扇'),
      h('div', { class: 'temp', 'data-list': 'fan_li' })
    )
    dom.net = {
      box: net.querySelector('.net'),
      temp: net.querySelector('.temp'),
      fan: net.querySelector('[data-list="fan_li"]')
    }

    const proc = $('#proc'),
      input = h('input', {
        type: 'search',
        placeholder: '按名称或 PID 过滤',
        oninput: () => {
          proc_text = input.value
          procRender()
        }
      })
    proc.append(
      h('h2', {}, '进程 ', h('b', { class: 'count' })),
      h(
        'div',
        { class: 'proc-body', 'data-list': 'process_li' },
        h('div', { class: 'tool' }, input),
        h(
          'div',
          { class: 'table-wrap' },
          h(
            'table',
            { class: 'proc-table' },
            h(
              'thead',
              {},
              h(
                'tr',
                {},
                ...PROC_COL_LI.map(([col, label, cell]) =>
                  h(
                    'th',
                    {
                      'data-col': col,
                      class: cell({})[0],
                      onclick: () => {
                        proc_sort_by = col
                        procRender()
                      }
                    },
                    label
                  )
                )
              )
            ),
            h('tbody')
          )
        )
      )
    )
    dom.proc = {
      head_li: [...proc.querySelectorAll('th')],
      body: proc.querySelector('tbody'),
      count: proc.querySelector('.count')
    }
    document.body.append(
      h(
        'aside',
        { class: 'detail', hidden: '' },
        h(
          'h2',
          {},
          h('b', { class: 'title' }),
          h('button', {
            class: 'close',
            type: 'button',
            text: '×',
            onclick: detailClose
          })
        ),
        h('div', { class: 'detail-body' })
      )
    )
    dom.detail = {
      box: document.querySelector('.detail'),
      title: document.querySelector('.detail .title'),
      body: document.querySelector('.detail-body')
    }
    document.addEventListener(
      'keydown',
      (event) => event.key === 'Escape' && detailClose()
    )

    for (const box of document.querySelectorAll('[data-list]'))
      if (absent.has(box.dataset.list))
        box.replaceChildren(h('p', { class: 'absent', text: ABSENT }))
  },
  panelUpdate = (round) => {
    headRender()
    cpuRender(round)
    memoryRender(round)
    netRender(round)
    dom.proc.count.textContent = round.proc_count + ' 个'
    procRender()
    if (detail_pid != null) detailRender()
  }

export { panelInit, panelUpdate }
