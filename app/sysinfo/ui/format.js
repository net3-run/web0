// Numbers as the panel shows them.

const UNIT_LI = ['B', 'KB', 'MB', 'GB', 'TB', 'PB'],
  // 1024 based: two decimals under ten, one under a hundred, none above.
  fmtBytes = (n) => {
    let at = 0
    while (n >= 1024 && at < UNIT_LI.length - 1) {
      n /= 1024
      ++at
    }
    return (
      (at === 0
        ? String(Math.round(n))
        : n < 10
          ? n.toFixed(2)
          : n < 100
            ? n.toFixed(1)
            : String(Math.round(n))) +
      ' ' +
      UNIT_LI[at]
    )
  },
  fmtRate = (n) => fmtBytes(n) + '/s',
  fmtPct = (share) => (share * 100).toFixed(share < 0.1 ? 1 : 0) + '%',
  // Seconds of the day as `d天 h小时 m分`.
  fmtUptime = (sec) => {
    const d = Math.floor(sec / 86400),
      h = Math.floor((sec % 86400) / 3600),
      m = Math.floor((sec % 3600) / 60)
    return (d ? d + '天 ' : '') + h + '小时 ' + m + '分'
  },
  fmtDur = (sec) => {
    const h = Math.floor(sec / 3600),
      m = String(Math.floor((sec % 3600) / 60)).padStart(2, '0')
    return (h ? h + ':' : '') + m + ':' + String(sec % 60).padStart(2, '0')
  },
  fmtTemp = (c) => (c == null ? '—' : c.toFixed(0) + '°C')

export { fmtBytes, fmtDur, fmtPct, fmtRate, fmtTemp, fmtUptime }
