// The name of a plugin is the name of its module of JS, which the macro, the
// build and the host agree on; the client holds modules of its own, whose
// plugin never loads.

export const NAME_RE = /^[a-z_][a-z0-9_]*$/,
  RESERVED_LI = ['window', 'app', 'tray']
