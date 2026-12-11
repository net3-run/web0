//! The binary: two commands on the first page of a debugger, the result on
//! the standard output, and an exit code for what went wrong.

use std::{
  env, fs,
  io::{self, Write},
  process::ExitCode,
};

use web0_cdp::{
  Result,
  conn::{Client, Endpoint, Target},
  error::Error,
};

/// What the binary takes, printed for `--help` and for a wrong use.
const USAGE: &str = "web0-cdp -p <n> | --port <n> | --port=<n> eval '<expression>'
web0-cdp -p <n> | --port <n> | --port=<n> screenshot <file.png>
The exit code: 0 what was asked came out, 2 a wrong use, 3 nothing
answers on the port, 4 the page threw, 1 anything else.
";

/// What is said where the port is missing, or is not a number.
const PORT_TEXT: &str = "--port or -p wants a number";

fn main() -> ExitCode {
  match run(env::args().skip(1)) {
    Ok(code) => code,
    Err(error) => {
      eprintln!("web0-cdp: {error}");
      ExitCode::from(error.code() as u8)
    }
  }
}

/// The command line: the port, then `eval` with an expression or `screenshot`
/// with a file.
fn run<I: Iterator<Item = String>>(arg_li: I) -> Result<ExitCode> {
  let mut port: Option<u16> = None;
  let mut rest_li = Vec::with_capacity(2);
  let mut arg_li = arg_li.into_iter();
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
