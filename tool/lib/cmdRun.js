// Runs a command, returns [exit_code, combined output].
const cmdRun = async (cmd_li, cwd) => {
  const proc = Bun.spawn(cmd_li, {
    cwd,
    env: process.env,
    stdin: 'ignore',
    stdout: 'pipe',
    stderr: 'pipe'
  })
  const [out, err, code] = await Promise.all([
    new Response(proc.stdout).text(),
    new Response(proc.stderr).text(),
    proc.exited
  ])
  return [code, out + err]
}

export default cmdRun
