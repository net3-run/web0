// Runs a command in `cwd` with the environment `env`. Captured, it returns
// [exit_code, output] with stdout and stderr joined; shown, the output goes
// straight to the terminal for a long download and the output is ''.
const cmdRun = async (cmd_li, cwd, is_show = false, env = process.env) => {
  const proc = Bun.spawn(cmd_li, {
    cwd,
    env,
    ...(is_show
      ? { stdin: 'inherit', stdout: 'inherit', stderr: 'inherit' }
      : { stdin: 'ignore', stdout: 'pipe', stderr: 'pipe' })
  })
  if (is_show) return [await proc.exited, '']
  const [out, err, code] = await Promise.all([
    new Response(proc.stdout).text(),
    new Response(proc.stderr).text(),
    proc.exited
  ])
  return [code, out + err]
}

export default cmdRun
