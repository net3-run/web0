//! The script of a visual test: the page to open, the size to open it in, and
//! the steps that walk it. NestedText, an item a step, six kinds of step.

use std::{
  fmt, fs,
  path::{Component, Path},
  str::FromStr,
};

use serde::Deserialize;
use sonic_rs::{JsonValueTrait, Value};

use crate::{Result, error::Error};

/// The page of a script that names no size.
pub const WIDTH: u32 = 1280;
pub const HEIGHT: u32 = 800;

/// The scale of a script that names no device ratio.
pub const DPR: f64 = 1.0;

/// The share of the pixels that may differ, in percent, where a script names
/// no threshold: the raster of the same font differs a little over platforms.
pub const THRESHOLD: f64 = 0.5;

/// The size of a page, in CSS pixels.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Size {
  pub width: u32,
  pub height: u32,
}

impl Size {
  pub const fn new(width: u32, height: u32) -> Self {
    Self { width, height }
  }

  /// `1280x800`, the spelling of `size` and of `--size`.
  pub fn parse(text: &str) -> Result<Self> {
    let bad = || Error::Spec(format!("`{text}` is <width>x<height>, not a size").into());
    let (width, height) = text.split_once('x').ok_or_else(bad)?;
    let width = width.trim().parse().map_err(|_| bad())?;
    let height = height.trim().parse().map_err(|_| bad())?;
    if width == 0 || height == 0 {
      return Err(bad());
    }
    Ok(Self { width, height })
  }
}

impl fmt::Display for Size {
  fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
    write!(formatter, "{}x{}", self.width, self.height)
  }
}

impl FromStr for Size {
  type Err = Error;

  fn from_str(text: &str) -> Result<Self> {
    Self::parse(text)
  }
}

/// The script of a visual test.
#[derive(Debug)]
pub struct Spec {
  /// The page under the site root, `index.html`.
  pub open: String,
  pub size: Size,
  /// The device ratio the page is laid out in.
  pub dpr: f64,
  /// The share of the pixels that may differ, in percent.
  pub threshold: f64,
  pub step_li: Vec<Step>,
}

/// One step of the script.
#[derive(Debug, Clone, PartialEq)]
pub enum Step {
  /// Waits for an element to come.
  Wait { selector: String },
  /// Waits a time.
  WaitMs { ms: u64 },
  /// Writes the page to a PNG, and compares it with the golden where there is one.
  Shot {
    file: String,
    golden: Option<String>,
  },
  /// Evaluates an expression, and compares the result where the script says
  /// what it should be.
  Eval { js: String, expect: Option<Expect> },
  /// Clicks the middle of an element.
  Click { selector: String },
  /// Focuses an element and inserts text into it.
  Type { selector: String, text: String },
}

impl Step {
  pub fn name(&self) -> &'static str {
    match self {
      Self::Wait { .. } => "wait",
      Self::WaitMs { .. } => "wait_ms",
      Self::Shot { .. } => "shot",
      Self::Eval { .. } => "eval",
      Self::Click { .. } => "click",
      Self::Type { .. } => "type",
    }
  }

  /// What the step works on, for the report.
  pub fn detail(&self) -> String {
    match self {
      Self::Wait { selector } | Self::Click { selector } => selector.clone(),
      Self::WaitMs { ms } => format!("{ms} ms"),
      Self::Shot { file, .. } => file.clone(),
      Self::Eval { js, .. } => js.clone(),
      Self::Type { selector, .. } => selector.clone(),
    }
  }
}

/// What the result of an `eval` should be.
#[derive(Debug, Clone, PartialEq)]
pub enum Expect {
  Bool(bool),
  Num(f64),
  Text(Box<str>),
  Null,
}

impl Expect {
  /// A leaf of NestedText is text: `true` and `false` read as booleans, a
  /// number as a number, `null` as nothing, the rest as text.
  pub fn parse(text: &str) -> Self {
    match text {
      "true" => Self::Bool(true),
      "false" => Self::Bool(false),
      "null" => Self::Null,
      _ => match text.parse::<f64>() {
        Ok(num) if num.is_finite() => Self::Num(num),
        _ => Self::Text(text.into()),
      },
    }
  }

  pub fn matches(&self, value: &Value) -> bool {
    match self {
      Self::Bool(want) => value.as_bool() == Some(*want),
      Self::Num(want) => value.as_f64() == Some(*want),
      Self::Text(want) => value.as_str() == Some(want),
      Self::Null => value.is_null(),
    }
  }

  /// The expectation as text, for what a failed `eval` says.
  pub fn text(&self) -> String {
    match self {
      Self::Bool(want) => want.to_string(),
      Self::Num(want) => want.to_string(),
      Self::Text(want) => format!("\"{want}\""),
      Self::Null => "null".into(),
    }
  }
}

impl Spec {
  pub fn parse(text: &str) -> Result<Self> {
    let raw: RawSpec =
      serde_nt::from_str(text).map_err(|error| Error::Spec(error.to_string().into()))?;
    raw.build()
  }

  pub fn read(path: &Path) -> Result<Self> {
    let text = fs::read_to_string(path)
      .map_err(|error| Error::Spec(format!("{}: {error}", path.display()).into()))?;
    Self::parse(&text)
  }
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSpec {
  open: String,
  size: Option<String>,
  dpr: Option<f64>,
  threshold: Option<f64>,
  threshold_macos: Option<f64>,
  threshold_win: Option<f64>,
  threshold_linux: Option<f64>,
  #[serde(default)]
  step_li: Vec<RawStep>,
}

impl RawSpec {
  fn build(self) -> Result<Spec> {
    let open = leaf(&self.open);
    if open.is_empty() {
      return Err(Error::Spec("`open` wants a page".into()));
    }
    let size = match &self.size {
      Some(text) => Size::parse(leaf(text))?,
      None => Size::new(WIDTH, HEIGHT),
    };
    let dpr = self.dpr.unwrap_or(DPR);
    if !dpr.is_finite() || dpr <= 0.0 {
      return Err(Error::Spec(format!("`dpr` {dpr} is no scale").into()));
    }
    // A platform may carry its own raster: the threshold of the script is for
    // every platform it does not name.
    let own = if cfg!(target_os = "macos") {
      self.threshold_macos
    } else if cfg!(target_os = "windows") {
      self.threshold_win
    } else {
      self.threshold_linux
    };
    let threshold = own.or(self.threshold).unwrap_or(THRESHOLD);
    if !threshold.is_finite() || threshold < 0.0 {
      return Err(Error::Spec(
        format!("`threshold` {threshold} is no share").into(),
      ));
    }
    let step_li = self
      .step_li
      .into_iter()
      .enumerate()
      .map(|(at, raw)| raw.build(at))
      .collect::<Result<Vec<_>>>()?;
    Ok(Spec {
      open: open.to_owned(),
      size,
      dpr,
      threshold,
      step_li,
    })
  }
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawStep {
  wait: Option<String>,
  wait_ms: Option<u64>,
  shot: Option<String>,
  golden: Option<String>,
  eval: Option<String>,
  expect: Option<String>,
  click: Option<String>,
  #[serde(rename = "type")]
  type_: Option<String>,
  text: Option<String>,
}

impl RawStep {
  fn build(self, at: usize) -> Result<Step> {
    let number = at + 1;
    let fail = |what: String| Error::Spec(format!("step {number}: {what}").into());
    let key_li = [
      ("wait", self.wait.is_some()),
      ("wait_ms", self.wait_ms.is_some()),
      ("shot", self.shot.is_some()),
      ("eval", self.eval.is_some()),
      ("click", self.click.is_some()),
      ("type", self.type_.is_some()),
    ];
    let mut key_it = key_li
      .into_iter()
      .filter(|(_, on)| *on)
      .map(|(name, _)| name);
    let Some(name) = key_it.next() else {
      return Err(fail(
        "no step; one of wait, wait_ms, shot, eval, click, type".into(),
      ));
    };
    if let Some(other) = key_it.next() {
      return Err(fail(format!("`{name}` and `{other}` in one step")));
    }
    let (has_golden, has_expect, has_text) = (
      self.golden.is_some(),
      self.expect.is_some(),
      self.text.is_some(),
    );
    let step = match name {
      "wait" => Step::Wait {
        selector: non_empty(self.wait, name, &fail)?,
      },
      "wait_ms" => Step::WaitMs {
        ms: self.wait_ms.expect("wait_ms of the key"),
      },
      "shot" => {
        let file = non_empty(self.shot, name, &fail)?;
        if let Some(golden) = self.golden {
          let golden = leaf(&golden).to_owned();
          no_escape(&golden, "golden", &fail)?;
          no_escape(&file, "shot", &fail)?;
          Step::Shot {
            file,
            golden: Some(golden),
          }
        } else {
          no_escape(&file, "shot", &fail)?;
          Step::Shot { file, golden: None }
        }
      }
      "eval" => Step::Eval {
        js: non_empty(self.eval, name, &fail)?,
        expect: self.expect.map(|text| Expect::parse(leaf(&text))),
      },
      "click" => Step::Click {
        selector: non_empty(self.click, name, &fail)?,
      },
      _ => Step::Type {
        selector: non_empty(self.type_, name, &fail)?,
        text: self
          .text
          .map(|text| leaf(&text).to_owned())
          .ok_or_else(|| fail("`type` wants `text`".into()))?,
      },
    };
    if has_golden && !matches!(step, Step::Shot { .. }) {
      return Err(fail("`golden` goes with `shot`".into()));
    }
    if has_expect && !matches!(step, Step::Eval { .. }) {
      return Err(fail("`expect` goes with `eval`".into()));
    }
    if has_text && !matches!(step, Step::Type { .. }) {
      return Err(fail("`text` goes with `type`".into()));
    }
    Ok(step)
  }
}

fn non_empty(value: Option<String>, key: &str, fail: &impl Fn(String) -> Error) -> Result<String> {
  let text = value.expect("a key that is on");
  let text = leaf(&text);
  if text.is_empty() {
    return Err(fail(format!("`{key}` wants a value")));
  }
  Ok(text.to_owned())
}

/// NestedText leaves are as they are, but a leaf that starts and ends with
/// the same quote reads as what is between them: the scripts of a page are
/// written for a person, and a selector with a space is easier to read in
/// quotes.
fn leaf(text: &str) -> &str {
  let raw = text.as_bytes();
  raw
    .len()
    .checked_sub(2)
    .filter(|_| matches!(raw[0], b'"' | b'\'') && raw[raw.len() - 1] == raw[0])
    .map_or(text, |end| &text[1..=end])
}

/// A file under the output directory: a path with no root and no step back.
fn no_escape(text: &str, key: &str, fail: &impl Fn(String) -> Error) -> Result<()> {
  let path = Path::new(text);
  if path.is_absolute()
    || !path
      .components()
      .all(|part| matches!(part, Component::Normal(_)))
  {
    return Err(fail(format!(
      "`{key}` {text} is a path under the output directory"
    )));
  }
  Ok(())
}
