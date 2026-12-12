//! The binary: two commands on the first page of a debugger, and a script of
//! visual tests that opens a browser of its own; the result on the standard
//! output, and an exit code for what went wrong.

use std::{
  env, fs,
  io::{self, Write},
  path::{Path, PathBuf},
  process::ExitCode,
  thread,
  time::{Duration, Instant},
};

use sonic_rs::{JsonValueTrait, Value};
use web0_cdp::{
  Result, compare,
  conn::{Client, Endpoint, Target},
  error::{EXIT_FAIL, Error},
  launch::{self, App, Launch, Site},
  server::Server,
  spec::{Spec, Step},
};

/// What the binary takes, printed for `--help` and for a wrong use.
const USAGE: &str = "web0-cdp -p <n> | --port <n> | --port=<n> eval '<expression>'
web0-cdp -p <n> | --port <n> | --port=<n> screenshot <file.png>
web0-cdp run <script.nt> --chrome | --app <bundle|dir> [--entry <file>] [--out <dir>]
The exit code: 0 what was asked came out, 2 a wrong use or a broken script,
3 nothing answers on the port or the browser did not come up, 4 a step of the
script failed, 1 anything else.
";

/// What `run` takes.
const RUN_USAGE: &str = "web0-cdp run <script.nt> --chrome | --app <bundle|dir> \
[--entry <file>] [--out <dir>]
--chrome serves the ui directory of the app over the loopback and drives the
Chrome of this machine; --app drives the client in the bundle or directory,
offscreen. The report goes to <out>/report.md, the screenshots beside it.
";

/// What is said where the port is missing, or is not a number.
const PORT_TEXT: &str = "--port or -p wants a number";

/// How long a selector waits to come, and a page to load.
const WAIT: Duration = Duration::from_secs(15);

/// That time in the milliseconds a page counts a timer in.
const WAIT_MS: u128 = WAIT.as_millis();

fn main() -> ExitCode {
  match run(env::args().skip(1)) {
    Ok(code) => code,
    Err(error) => {
      eprintln!("web0-cdp: {error}");
      ExitCode::from(error.code() as u8)
    }
  }
}

/// The command line: the port and `eval` or `screenshot`, or `run` and a
/// script.
fn run<I: Iterator<Item = String>>(arg_li: I) -> Result<ExitCode> {
  let mut arg_li = arg_li.into_iter().peekable();
  if arg_li.peek().is_some_and(|arg| arg == "run") {
    arg_li.next();
    let arg_li: Vec<String> = arg_li.collect();
    return match parse_run(&arg_li)? {
      Some(arg) => run_script(arg),
      None => Ok(ExitCode::SUCCESS),
    };
  }
  let mut port: Option<u16> = None;
  let mut rest_li = Vec::with_capacity(2);
  while let Some(arg) = arg_li.next() {
    // `-p 9222`, `--port 9222` and `--port=9222` name the port alike.
    let taken = match arg.as_str() {
      "--port" | "-p" => Some(
        arg_li
          .next()
          .ok_or_else(|| Error::Usage(PORT_TEXT.into()))?,
      ),
      _ => None,
    };
    if let Some(text) = arg.strip_prefix("--port=").or(taken.as_deref()) {
      port = Some(
        text
          .parse()
          .ok()
          .ok_or_else(|| Error::Usage(PORT_TEXT.into()))?,
      );
      continue;
    }
    match arg.as_str() {
      "--help" | "-h" => {
        writeln!(io::stdout(), "{USAGE}")?;
        return Ok(ExitCode::SUCCESS);
      }
      _ => rest_li.push(arg),
    }
  }
  let Some(port) = port else {
    return Err(Error::Usage("--port is required".into()));
  };
  let rest_li: Vec<&str> = rest_li.iter().map(String::as_str).collect();
  let (command, arg) = match rest_li.as_slice() {
    ["eval", expression] => ("eval", *expression),
    ["screenshot", file] => ("screenshot", *file),
    _ => {
      return Err(Error::Usage(
        "eval wants an expression, screenshot wants a file".into(),
      ));
    }
  };
  let mut client = Client::open(Endpoint::Http(format!("http://127.0.0.1:{port}").into()))?;
  let page = client.page()?;
  match command {
    "eval" => eval(&mut client, &page, arg),
    _ => screenshot(&mut client, &page, arg),
  }
}

/// The evaluation on the first page, what it came to as JSON.
fn eval(client: &mut Client, page: &Target, expression: &str) -> Result<ExitCode> {
  let value = client.evaluate(page, expression)?;
  writeln!(io::stdout().lock(), "{}", sonic_rs::to_string(&value)?)?;
  Ok(ExitCode::SUCCESS)
}

/// The first page as a PNG, in a file.
fn screenshot(client: &mut Client, page: &Target, file: &str) -> Result<ExitCode> {
  fs::write(file, client.screenshot(page)?)?;
  Ok(ExitCode::SUCCESS)
}

/// What a `run` was asked for.
struct RunArg {
  /// The script of visual tests, NestedText.
  script: String,
  /// The client to drive, where the Chrome of the machine is not.
  app: Option<String>,
  /// A startup script in place of the one of the app.
  entry: Option<String>,
  out: String,
}

/// The `run` command line. None where it asked for the usage.
fn parse_run(arg_li: &[String]) -> Result<Option<RunArg>> {
  let mut arg = RunArg {
    script: String::new(),
    app: None,
    entry: None,
    out: "out".into(),
  };
  let mut chrome = false;
  let mut script: Option<String> = None;
  let mut arg_li = arg_li.iter();
  while let Some(text) = arg_li.next() {
    match text.as_str() {
      "--chrome" => chrome = true,
      "--app" => arg.app = Some(value_of(&mut arg_li, "--app")?),
      "--entry" => arg.entry = Some(value_of(&mut arg_li, "--entry")?),
      "--out" => arg.out = value_of(&mut arg_li, "--out")?,
      "--help" | "-h" => {
        writeln!(io::stdout(), "{RUN_USAGE}")?;
        return Ok(None);
      }
      _ if text.starts_with('-') => {
        return Err(Error::Usage(format!("unknown `{text}`").into()));
      }
      _ if script.is_some() => {
        return Err(Error::Usage("run wants one script".into()));
      }
      _ => script = Some(text.clone()),
    }
  }
  let Some(script) = script else {
    return Err(Error::Usage("run wants a script".into()));
  };
  arg.script = script;
  match (chrome, arg.app.is_some()) {
    (true, true) => Err(Error::Usage("--chrome and --app go one at a time".into())),
    (false, false) => Err(Error::Usage("run wants --chrome or --app".into())),
    (true, false) if arg.entry.is_some() => Err(Error::Usage(
      "--entry goes with --app: --chrome serves the app itself".into(),
    )),
    _ => Ok(Some(arg)),
  }
}

fn value_of<'a>(arg_li: &mut impl Iterator<Item = &'a String>, flag: &str) -> Result<String> {
  arg_li
    .next()
    .cloned()
    .ok_or_else(|| Error::Usage(format!("{flag} wants a value").into()))
}

/// A step of a script, and what it came to.
struct Row {
  step: &'static str,
  detail: String,
  pass: bool,
  /// Why it failed, empty where it passed.
  what: String,
  ms: u128,
  /// The share of the pixels that differ, in percent, for a shot with a golden.
  diff: Option<f64>,
}

/// What a script came to: the rows of the report, and the step that stopped
/// it where one did.
struct Outcome {
  row_li: Vec<Row>,
  fail_at: Option<usize>,
}

/// What one step came to.
struct StepOut {
  pass: bool,
  what: String,
  diff: Option<f64>,
}

impl StepOut {
  fn ok() -> Self {
    Self {
      pass: true,
      what: String::new(),
      diff: None,
    }
  }

  fn fail(what: impl Into<String>) -> Self {
    Self {
      pass: false,
      what: what.into(),
      diff: None,
    }
  }
}

/// Runs the script: the app or the Chrome, the report and the pictures.
fn run_script(arg: RunArg) -> Result<ExitCode> {
  let script = Path::new(&arg.script);
  let spec = Spec::read(script)?;
  let out = PathBuf::from(&arg.out);
  fs::create_dir_all(&out)?;
  let script_dir = script.parent().unwrap_or_else(|| Path::new("."));
  #[cfg(unix)]
  launch::trap_interrupt();
  let (launch, server, url) = match &arg.app {
    Some(app) => {
      let app = App::open(
        Path::new(app),
        arg.entry.as_deref().map(Path::new),
        &spec.open,
        spec.size,
      )?;
      let launch = Launch::app(app, spec.size)?;
      (launch, None, None)
    }
    None => {
      let site = Site::of_script(script)?;
      if !site.ui.is_dir() {
        return Err(Error::Spec(
          format!("no ui directory at {}", site.ui.display()).into(),
        ));
      }
      let server = Server::open(&site.ui)?;
      let launch = Launch::chrome()?;
      let url = format!("{}/{}", server.base(), spec.open.trim_start_matches('/'));
      (launch, Some(server), Some(url))
    }
  };
  let mut client = Client::open(Endpoint::Http(launch.base().into()))?;
  let page = client.page()?;
  client.viewport(&page, spec.size.width, spec.size.height, spec.dpr)?;
  // The load of the page is waited for as an event of the page, so the
  // events of it are asked for before the navigation that makes one.
  client.send(Some(&page), "Page.enable", Value::new_null())?;
  if let Some(url) = url {
    client.navigate(&page, &url)?;
  }
  await_load(&mut client, &page)?;
  let outcome = walk(&mut client, &page, &spec, &out, script_dir)?;
  let report = write_report(&out, &arg, &spec, &outcome)?;
  let _ = client.close();
  launch.close();
  drop(server);
  match outcome.fail_at {
    None => {
      writeln!(
        io::stdout().lock(),
        "{} steps passed; report: {}",
        outcome.row_li.len(),
        report.display()
      )?;
    }
    Some(at) => {
      writeln!(
        io::stdout().lock(),
        "{} steps, failed at {}; report: {}",
        outcome.row_li.len(),
        at + 1,
        report.display()
      )?;
      return Ok(ExitCode::from(EXIT_FAIL as u8));
    }
  }
  Ok(ExitCode::SUCCESS)
}

/// Waits for the page to finish loading, so the first step starts at a page
/// that is there. A page that has loaded already says so; one that has not
/// says it with the event of its load.
fn await_load(client: &mut Client, page: &Target) -> Result<()> {
  // The blank page the target starts at is complete as well: the href is
  // what says the navigation came.
  if client
    .evaluate(
      page,
      "document.readyState === 'complete' && location.href !== 'about:blank'",
    )?
    .as_bool()
    == Some(true)
  {
    return Ok(());
  }
  client
    .event_wait(Some(page), "Page.loadEventFired", WAIT)
    .map(|_| ())
}

/// Walks the steps, and stops at the first that fails.
fn walk(
  client: &mut Client,
  page: &Target,
  spec: &Spec,
  out: &Path,
  script_dir: &Path,
) -> Result<Outcome> {
  let mut row_li = Vec::with_capacity(spec.step_li.len());
  for (at, step) in spec.step_li.iter().enumerate() {
    let start = Instant::now();
    let step_out = step_run(client, page, spec, step, out, script_dir)?;
    let pass = step_out.pass;
    row_li.push(Row {
      step: step.name(),
      detail: step.detail(),
      pass,
      what: step_out.what,
      ms: start.elapsed().as_millis(),
      diff: step_out.diff,
    });
    if !pass {
      return Ok(Outcome {
        row_li,
        fail_at: Some(at),
      });
    }
  }
  Ok(Outcome {
    row_li,
    fail_at: None,
  })
}

/// One step. An [`Err`] is the protocol or the browser giving way; a step
/// that came out wrong is a pass of false.
fn step_run(
  client: &mut Client,
  page: &Target,
  spec: &Spec,
  step: &Step,
  out: &Path,
  script_dir: &Path,
) -> Result<StepOut> {
  match walk_step(client, page, spec, step, out, script_dir) {
    // A throw is the step failing, not the run: the report says which one.
    Err(Error::Throw(text)) => Ok(StepOut::fail(format!("the page threw: {text}"))),
    other => other,
  }
}

fn walk_step(
  client: &mut Client,
  page: &Target,
  spec: &Spec,
  step: &Step,
  out: &Path,
  script_dir: &Path,
) -> Result<StepOut> {
  match step {
    Step::Wait { selector } => {
      let want = sonic_rs::to_string(selector)?;
      // One evaluation waits in the page: the observer is the event that an
      // element came, and one timer is the end of the wait.
      let js = format!(
        "new Promise((resolve) => {{
          const done = (found) => {{ resolve(found) }};
          if (document.querySelector({want})) return done(true);
          const observer = new MutationObserver(() => {{
            if (!document.querySelector({want})) return;
            observer.disconnect();
            done(true);
          }});
          observer.observe(document.documentElement, {{
            childList: true, subtree: true, attributes: true,
          }});
          setTimeout(() => {{ observer.disconnect(); done(false) }}, {WAIT_MS});
        }})"
      );
      if client.evaluate(page, &js)?.as_bool() == Some(true) {
        return Ok(StepOut::ok());
      }
      Ok(StepOut::fail(format!(
        "no element matches `{selector}` within 15 s"
      )))
    }
    Step::WaitMs { ms } => {
      thread::sleep(Duration::from_millis(*ms));
      Ok(StepOut::ok())
    }
    Step::Shot { file, golden } => {
      shot(client, page, spec, file, golden.as_deref(), out, script_dir)
    }
    Step::Eval { js, expect } => {
      let value = client.evaluate(page, js)?;
      match expect {
        Some(expect) if !expect.matches(&value) => Ok(StepOut::fail(format!(
          "expected {}, got {}",
          expect.text(),
          sonic_rs::to_string(&value)?
        ))),
        _ => Ok(StepOut::ok()),
      }
    }
    Step::Click { selector } => click(client, page, selector),
    Step::Type { selector, text } => type_text(client, page, selector, text),
  }
}

/// A screenshot to the output directory, and the comparison with its golden
/// where the script names one.
fn shot(
  client: &mut Client,
  page: &Target,
  spec: &Spec,
  file: &str,
  golden: Option<&str>,
  out: &Path,
  script_dir: &Path,
) -> Result<StepOut> {
  let png = client.screenshot(page)?;
  let path = out.join(file);
  if let Some(parent) = path.parent() {
    fs::create_dir_all(parent)?;
  }
  fs::write(&path, &png)?;
  let Some(golden) = golden else {
    return Ok(StepOut::ok());
  };
  let golden_path = script_dir.join(golden);
  let Ok(golden_png) = fs::read(&golden_path) else {
    return Ok(StepOut::fail(format!(
      "no golden at {}",
      golden_path.display()
    )));
  };
  let diff = compare::compare(&golden_png, &png)?;
  let percent = diff.percent();
  if let Some(diff_png) = diff.png {
    fs::write(path.with_extension("diff.png"), diff_png)?;
  }
  if percent > spec.threshold {
    return Ok(StepOut {
      pass: false,
      what: format!("diff {percent:.2}% is past {:.2}%", spec.threshold),
      diff: Some(percent),
    });
  }
  Ok(StepOut {
    pass: true,
    what: String::new(),
    diff: Some(percent),
  })
}

/// Clicks the middle of an element, after bringing it into the viewport.
fn click(client: &mut Client, page: &Target, selector: &str) -> Result<StepOut> {
  let want = sonic_rs::to_string(selector)?;
  let js = format!(
    "(() => {{
      const el = document.querySelector({want});
      if (!el) return null;
      el.scrollIntoView({{ block: 'center', inline: 'center' }});
      const box = el.getBoundingClientRect();
      return {{ x: box.x + box.width / 2, y: box.y + box.height / 2 }};
    }})()"
  );
  let point = client.evaluate(page, &js)?;
  let (Some(x), Some(y)) = (
    point.get("x").and_then(Value::as_f64),
    point.get("y").and_then(Value::as_f64),
  ) else {
    return Ok(StepOut::fail(format!("no element matches `{selector}`")));
  };
  client.click(page, x, y)?;
  Ok(StepOut::ok())
}

/// Focuses an element and inserts text into it as a person types.
fn type_text(client: &mut Client, page: &Target, selector: &str, text: &str) -> Result<StepOut> {
  let want = sonic_rs::to_string(selector)?;
  let js = format!(
    "(() => {{
      const el = document.querySelector({want});
      if (!el) return false;
      el.focus();
      return true;
    }})()"
  );
  if client.evaluate(page, &js)?.as_bool() != Some(true) {
    return Ok(StepOut::fail(format!("no element matches `{selector}`")));
  }
  client.insert_text(page, text)?;
  Ok(StepOut::ok())
}

/// The table of the run: the steps, what they came to, and the paths.
fn write_report(out: &Path, arg: &RunArg, spec: &Spec, outcome: &Outcome) -> Result<PathBuf> {
  let browser = if arg.app.is_some() {
    "client"
  } else {
    "chrome"
  };
  let mut text = format!(
    "# web0-cdp run\n\n- script: `{}`\n- page: `{}`\n- size: {} at {}\n- browser: {browser}\n",
    arg.script, spec.open, spec.size, spec.dpr
  );
  text.push_str("\n| # | step | result | ms | diff |\n| ---: | --- | --- | ---: | ---: |\n");
  for (at, row) in outcome.row_li.iter().enumerate() {
    let result = if row.pass {
      "pass".to_owned()
    } else {
      format!("fail: {}", row.what)
    };
    let diff = row
      .diff
      .map(|percent| format!("{percent:.2}%"))
      .unwrap_or_default();
    text.push_str(&format!(
      "| {} | {} {} | {} | {} | {diff} |\n",
      at + 1,
      row.step,
      cell(&row.detail),
      cell(&result),
      row.ms
    ));
  }
  if let Some(at) = outcome.fail_at {
    text.push_str(&format!(
      "\nStopped at step {}; the steps after it did not run.\n",
      at + 1
    ));
  }
  let path = out.join("report.md");
  fs::write(&path, text)?;
  Ok(path)
}

/// A cell of the table: one line, and no pipe of its own.
fn cell(text: &str) -> String {
  text.replace('|', "\\|").replace('\n', " ")
}
