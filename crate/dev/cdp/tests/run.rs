//! The script of visual tests against the Chrome of this machine, the static
//! server under it, the comparison of a shot with its golden, and the browsers
//! a run leaves behind. Where there is no Chrome the tests say so and pass.

use std::{
  env, fs,
  io::{Read, Write},
  net::TcpStream,
  path::{Path, PathBuf},
  process::{self, Child, Command, Output, Stdio},
  thread,
  time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};

use image::{Rgba, RgbaImage};
use sonic_rs::json;
use web0_cdp::{
  compare::{self, png},
  launch::{self, App, Launch},
  server::Server,
  spec::{Expect, Size, Spec, Step},
};

/// The page of a fixture: a module sets the class the script waits for, a
/// button writes, and an input takes what is typed.
const HTML: &str = r#"<!doctype html>
<html lang="en">
  <head><meta charset="utf-8" /><title>fixture</title></head>
  <body>
    <div class="ready"></div>
    <button id="press" onclick="document.querySelector('#out').textContent = 'pressed'">press</button>
    <input id="text" />
    <p id="out"></p>
    <script type="module" src="./main.js"></script>
  </body>
</html>
"#;

/// The module of the page proves the server names it a script: a browser runs
/// a module only when its type is one.
const MAIN_JS: &str = "document.querySelector('.ready').classList.add('done')\n";

/// A page whose nodes come after the load: a class on an element that is
/// there, and an element appended to the body.
const LATE_HTML: &str = r#"<!doctype html>
<html lang="en">
  <head><meta charset="utf-8" /><title>late</title></head>
  <body>
    <div id="target"></div>
    <script>
      setTimeout(() => {
        document.querySelector('#target').classList.add('on')
        const row = document.createElement('p')
        row.className = 'late'
        row.textContent = 'late'
        document.body.append(row)
      }, 100)
    </script>
  </body>
</html>
"#;

/// Whether there is a Chrome of this machine to run against.
fn chrome() -> bool {
  if launch::chrome_path().is_some() {
    return true;
  }
  eprintln!("skip: no Chrome on this machine to run against");
  false
}

#[test]
fn a_script_reads_the_six_steps() {
  let spec = Spec::parse(
    "open: index.html
size: 640x480
dpr: 2
threshold: 1.5
step_li:
  - wait: .row
  - wait_ms: 300
  - shot: page.png
    golden: golden/page.png
  - eval: 1 + 1
    expect: 2
  - click: \"#press\"
  - type: \"#text\"
    text: hello
",
  )
  .expect("the script");
  assert_eq!(spec.size, Size::new(640, 480));
  assert_eq!(spec.dpr, 2.0);
  assert_eq!(spec.threshold, 1.5);
  assert_eq!(spec.step_li.len(), 6);
  assert!(matches!(&spec.step_li[0], Step::Wait { selector } if selector == ".row"));
  assert!(matches!(&spec.step_li[1], Step::WaitMs { ms: 300 }));
  assert!(matches!(
    &spec.step_li[2],
    Step::Shot { file, golden } if file == "page.png" && golden.as_deref() == Some("golden/page.png")
  ));
  assert!(matches!(
    &spec.step_li[3],
    Step::Eval { expect: Some(Expect::Num(want)), .. } if *want == 2.0
  ));
  // The quotes of a leaf go: a selector with a space reads as itself.
  assert!(matches!(&spec.step_li[4], Step::Click { selector } if selector == "#press"));
  assert!(matches!(
    &spec.step_li[5],
    Step::Type { selector, text } if selector == "#text" && text == "hello"
  ));
}

#[test]
fn a_broken_script_names_its_step() {
  let case_li = [
    ("open: index.html\nstep_li:\n  - nope: 1\n", "nope"),
    (
      "open: index.html\nstep_li:\n  - wait: .a\n    click: .b\n",
      "one step",
    ),
    ("open: index.html\nstep_li:\n  - shot:\n", "no step"),
    (
      "open: index.html\nstep_li:\n  - click: .a\n    expect: true\n",
      "goes with `eval`",
    ),
    (
      "open: index.html\nstep_li:\n  - eval: 1\n    golden: a.png\n",
      "goes with `shot`",
    ),
    (
      "open: index.html\nstep_li:\n  - type: .a\n",
      "`type` wants `text`",
    ),
    ("open: index.html\nsize: big\n", "is <width>x<height>"),
    ("open: index.html\nstep_li:\n  - wait_ms: x\n", "u64"),
    ("open: index.html\nnope: 1\n", "nope"),
  ];
  for (text, want) in case_li {
    let error = match Spec::parse(text) {
      Ok(_) => panic!("the script parsed: {text}"),
      Err(error) => error.to_string(),
    };
    assert!(error.contains(want), "{error} does not say {want}");
  }
}

#[test]
fn an_expectation_is_typed() {
  assert!(Expect::parse("true").matches(&json!(true)));
  assert!(!Expect::parse("true").matches(&json!("true")));
  assert!(Expect::parse("2").matches(&json!(2)));
  assert!(!Expect::parse("2").matches(&json!("2")));
  assert!(Expect::parse("chrome").matches(&json!("chrome")));
  assert!(Expect::parse("null").matches(&sonic_rs::Value::new_null()));
  assert!(!Expect::parse("false").matches(&sonic_rs::Value::new_null()));
}

#[test]
fn the_site_is_served_on_the_loopback() {
  let dir = test_dir("server");
  fs::create_dir_all(&dir).expect("the directory of the test");
  fs::write(dir.join("page.html"), HTML).expect("the page");
  fs::write(dir.join("main.js"), MAIN_JS).expect("the module");
  let server = Server::open(&dir).expect("the server");
  let addr = server.base().trim_start_matches("http://").to_owned();

  let (head, body) = get(&addr, "/main.js");
  assert!(head.contains("200 OK"), "{head}");
  assert!(head.contains("Content-Type: text/javascript"), "{head}");
  assert_eq!(body, MAIN_JS);

  let (head, _) = get(&addr, "/page.html");
  assert!(head.contains("Content-Type: text/html"), "{head}");

  // A directory is its index, and a step back out of the root is nothing.
  fs::write(dir.join("index.html"), HTML).expect("the index");
  let (head, _) = get(&addr, "/");
  assert!(head.contains("200 OK"), "{head}");
  let (head, _) = get(&addr, "/../page.html");
  assert!(head.contains("404"), "{head}");
  let (head, _) = get(&addr, "/nope.js");
  assert!(head.contains("404"), "{head}");

  fs::remove_dir_all(&dir).expect("the directory goes");
}

#[test]
fn a_golden_and_a_shot_are_measured() {
  let golden = RgbaImage::from_pixel(100, 100, Rgba([10, 20, 30, 255]));
  let mut shot = golden.clone();
  let same = compare::compare(
    &png(&golden).expect("the PNG"),
    &png(&shot).expect("the PNG"),
  )
  .expect("the comparison");
  assert_eq!(same.ratio, 0.0);
  assert!(same.png.is_none());

  // A percent of the pixels is a percent of the difference.
  for at in 0..100 {
    shot.put_pixel(at % 100, at / 100, Rgba([255, 0, 0, 255]));
  }
  let diff = compare::compare(
    &png(&golden).expect("the PNG"),
    &png(&shot).expect("the PNG"),
  )
  .expect("the comparison");
  assert!((diff.percent() - 1.0).abs() < 1e-9, "{}", diff.percent());
  let marked = image::load_from_memory(&diff.png.expect("the diff PNG"))
    .expect("the diff")
    .to_rgba8();
  assert_eq!(marked.get_pixel(0, 0).0, [255, 0, 0, 255]);
  assert_eq!(marked.get_pixel(50, 50).0, [10, 20, 30, 255]);

  // A size that differs is every pixel of the shot.
  let small = RgbaImage::from_pixel(100, 99, Rgba([10, 20, 30, 255]));
  let diff = compare::compare(
    &png(&golden).expect("the PNG"),
    &png(&small).expect("the PNG"),
  )
  .expect("the comparison");
  assert_eq!(diff.ratio, 1.0);
}

#[test]
fn the_binary_runs_a_script_on_chrome() {
  if !chrome() {
    return;
  }
  let fixture = Fixture::new("pass");
  let script = fixture.script(
    "main.nt",
    "open: index.html
size: 640x480
dpr: 2
step_li:
  - wait: .ready.done
  - shot: first.png
  - eval: document.title
    expect: fixture
  - click: \"#press\"
  - eval: document.querySelector(\"#out\").textContent
    expect: pressed
  - type: \"#text\"
    text: hello
  - eval: document.querySelector(\"#text\").value
    expect: hello
  - wait_ms: 50
  - shot: second.png
",
  );
  let out = fixture.out("pass");
  let output = run_script(&script, &out);
  assert_eq!(
    output.status.code(),
    Some(0),
    "{}",
    String::from_utf8_lossy(&output.stderr)
  );
  let stdout = String::from_utf8_lossy(&output.stdout);
  assert_eq!(stdout.lines().count(), 1, "{stdout}");
  assert!(stdout.contains("9 steps passed"), "{stdout}");
  let report = fs::read_to_string(out.join("report.md")).expect("the report");
  assert!(
    report.contains("| 9 | shot second.png | pass |"),
    "{report}"
  );
  for file in ["first.png", "second.png"] {
    let png = fs::read(out.join(file)).expect("the shot");
    let image = image::load_from_memory(&png).expect("a PNG");
    assert_eq!(
      (image.width(), image.height()),
      (1280, 960),
      "{file} is the size at the device ratio"
    );
  }
}

#[test]
fn a_failed_step_is_the_one_the_report_names() {
  if !chrome() {
    return;
  }
  let fixture = Fixture::new("fail");
  let script = fixture.script(
    "main.nt",
    "open: index.html
step_li:
  - wait: .ready.done
  - eval: document.title
    expect: nope
  - shot: after.png
",
  );
  let out = fixture.out("fail");
  let output = run_script(&script, &out);
  assert_eq!(output.status.code(), Some(4));
  let stdout = String::from_utf8_lossy(&output.stdout);
  assert_eq!(stdout.lines().count(), 1, "{stdout}");
  assert!(stdout.contains("failed at 2"), "{stdout}");
  let report = fs::read_to_string(out.join("report.md")).expect("the report");
  assert!(
    report.contains("| 2 | eval document.title | fail: expected \"nope\", got \"fixture\""),
    "{report}"
  );
  assert!(!out.join("after.png").exists(), "the run stopped");
}

#[test]
fn a_wait_sees_a_node_the_page_adds_later() {
  if !chrome() {
    return;
  }
  let fixture = Fixture::new("late");
  fs::write(fixture.dir.join("ui/late.html"), LATE_HTML).expect("the page");
  let script = fixture.script(
    "main.nt",
    "open: late.html
step_li:
  - wait: \"#target.on\"
  - wait: .late
  - eval: document.querySelector('.late').textContent
    expect: late
",
  );
  let out = fixture.out("late");
  let output = run_script(&script, &out);
  assert_eq!(
    output.status.code(),
    Some(0),
    "{}",
    String::from_utf8_lossy(&output.stderr)
  );
  let stdout = String::from_utf8_lossy(&output.stdout);
  assert!(stdout.contains("3 steps passed"), "{stdout}");
}

#[test]
fn the_threshold_of_a_golden_is_the_one_of_the_script() {
  if !chrome() {
    return;
  }
  let fixture = Fixture::new("golden");
  let shot_script = fixture.script(
    "shot.nt",
    "open: index.html
size: 200x100
dpr: 1
step_li:
  - wait: .ready.done
  - shot: page.png
",
  );
  let first = fixture.out("first");
  let output = run_script(&shot_script, &first);
  assert_eq!(
    output.status.code(),
    Some(0),
    "{}",
    String::from_utf8_lossy(&output.stderr)
  );
  let golden_dir = fixture.dir.join("test/golden");
  fs::create_dir_all(&golden_dir).expect("the golden directory");
  // A percent of the pixels of the golden is painted: the shot will differ.
  let shot = image::load_from_memory(&fs::read(first.join("page.png")).expect("the shot"))
    .expect("the shot")
    .to_rgba8();
  let (width, height) = shot.dimensions();
  let mut golden = shot;
  let percent = (width as usize * height as usize) / 100;
  for at in 0..percent {
    golden.put_pixel(at as u32 % width, at as u32 / width, Rgba([255, 0, 0, 255]));
  }
  fs::write(golden_dir.join("page.png"), png(&golden).expect("the PNG")).expect("the golden");

  let diff_script = fixture.script(
    "diff.nt",
    "open: index.html
size: 200x100
dpr: 1
threshold: 0.5
step_li:
  - wait: .ready.done
  - shot: page.png
    golden: golden/page.png
",
  );
  let strict = fixture.out("strict");
  let output = run_script(&diff_script, &strict);
  assert_eq!(output.status.code(), Some(4));
  let report = fs::read_to_string(strict.join("report.md")).expect("the report");
  assert!(report.contains("is past 0.50%"), "{report}");
  assert!(strict.join("page.diff.png").exists(), "the diff picture");

  let wide_script = fixture.script(
    "wide.nt",
    "open: index.html
size: 200x100
dpr: 1
threshold: 2
step_li:
  - wait: .ready.done
  - shot: page.png
    golden: golden/page.png
",
  );
  let wide = fixture.out("wide");
  let output = run_script(&wide_script, &wide);
  assert_eq!(
    output.status.code(),
    Some(0),
    "{}",
    String::from_utf8_lossy(&output.stderr)
  );
}

#[cfg(unix)]
#[test]
fn a_bad_step_leaves_no_browser() {
  if !chrome() {
    return;
  }
  let fixture = Fixture::new("clean");
  let script = fixture.script(
    "main.nt",
    "open: index.html
step_li:
  - wait: .ready.done
  - click: .missing
",
  );
  let out = fixture.out("clean");
  let child = spawn_script(&script, &out);
  let marker = format!("web0-run-{}-", child.id());
  let output = child.wait_with_output().expect("the end of the run");
  assert_eq!(output.status.code(), Some(4));
  assert_no_marker(&marker);
}

#[cfg(unix)]
#[test]
fn a_browser_that_dies_leaves_nothing() {
  if !chrome() {
    return;
  }
  let fixture = Fixture::new("crash");
  let script = fixture.script(
    "main.nt",
    "open: index.html
step_li:
  - wait: .never
",
  );
  let out = fixture.out("crash");
  let child = spawn_script(&script, &out);
  let marker = format!("web0-run-{}-", child.id());
  let pid = wait_marker(&marker, Duration::from_secs(15)).expect("the browser came up");
  unsafe {
    libc::kill(pid as i32, libc::SIGKILL);
  }
  let output = child.wait_with_output().expect("the end of the run");
  assert!(output.status.code().is_some(), "the run ended");
  assert_no_marker(&marker);
}

#[cfg(unix)]
#[test]
fn a_ctrl_c_takes_the_browser_with_it() {
  if !chrome() {
    return;
  }
  let fixture = Fixture::new("interrupt");
  let script = fixture.script(
    "main.nt",
    "open: index.html
step_li:
  - wait: .ready.done
  - wait_ms: 20000
",
  );
  let out = fixture.out("interrupt");
  let child = spawn_script(&script, &out);
  let marker = format!("web0-run-{}-", child.id());
  wait_marker(&marker, Duration::from_secs(15)).expect("the browser came up");
  unsafe {
    libc::kill(child.id() as i32, libc::SIGINT);
  }
  let output = child.wait_with_output().expect("the end of the run");
  assert_eq!(output.status.code(), Some(130));
  assert_no_pid(&marker);
  // The profile of the browser goes with the process of the test: the signal
  // handler reaches no sweep of its own.
  sweep_marker(&marker);
}

// What the client makes of the script, the page over `app://localhost`, waits
// on 1501 and 1502: the launch itself is here, the page is not.
#[test]
fn a_directory_without_a_script_gets_one_and_loses_it() {
  // The app of the tree, less what a client makes of it: the manifest is the
  // one of a real app, and so is the page its startup script opens.
  let dir = test_dir("app");
  fs::create_dir_all(&dir).expect("the app directory");
  let real = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../app/sysinfo");
  fs::copy(real.join("web0.nt"), dir.join("web0.nt")).expect("the manifest");
  copy_dir(&real.join("ui"), &dir.join("ui"));
  let app = App::open(&dir, None, "index.html", Size::new(1024, 768)).expect("the app");
  let text = fs::read_to_string(&app.entry).expect("the startup script");
  assert!(text.contains("loadPlugin([\"sysinfo\"])"), "{text}");
  assert!(
    text.contains("allow('app://localhost', ['plugin:*'])"),
    "{text}"
  );
  assert!(text.contains("url: \"ui/index.html\""), "{text}");
  assert!(text.contains("width: 1024"), "{text}");
  assert!(text.contains("height: 768"), "{text}");
  assert_eq!(app.entry, dir.join("main.js"));
  drop(app);
  assert!(!dir.join("main.js").exists(), "the made script goes");

  // A script this made, left by a run that ended without its sweep, is made
  // again for the script at hand.
  fs::write(
    dir.join("main.js"),
    "// Generated by web0-cdp run: the script of another run\n",
  )
  .expect("the script of a run before");
  let app = App::open(&dir, None, "index.html", Size::new(320, 240)).expect("the app");
  let text = fs::read_to_string(&app.entry).expect("the startup script");
  assert!(text.contains("width: 320"), "{text}");
  drop(app);
  assert!(!dir.join("main.js").exists(), "the made script goes");

  // A script given is the script used, and none is made.
  let entry = dir.join("other.js");
  fs::write(&entry, "// the script of the app\n").expect("the entry");
  let app = App::open(
    &dir,
    Some(entry.as_path()),
    "index.html",
    Size::new(1024, 768),
  )
  .expect("the app");
  assert_eq!(app.entry, entry);
  assert!(!dir.join("main.js").exists(), "no script of its own");
  drop(app);

  #[cfg(unix)]
  {
    use std::os::unix::fs::PermissionsExt;
    let locked = test_dir("locked");
    fs::create_dir_all(locked.join("ui")).expect("the ui directory");
    fs::write(
      locked.join("web0.nt"),
      "name: demo\nid: org.web0.demo\nversion: 0.1.0\nui_dir: ui\n",
    )
    .expect("the manifest");
    let perms = fs::metadata(&locked).expect("the directory").permissions();
    fs::set_permissions(&locked, fs::Permissions::from_mode(0o555)).expect("read only");
    let error = match App::open(&locked, None, "index.html", Size::new(100, 100)) {
      Ok(_) => panic!("a read only directory takes no script"),
      Err(error) => error.to_string(),
    };
    fs::set_permissions(&locked, perms).expect("writable again");
    assert!(error.contains("--entry"), "{error}");
    fs::remove_dir_all(&locked).expect("the directory goes");
  }
  fs::remove_dir_all(&dir).expect("the directory goes");
}

#[cfg(unix)]
#[test]
fn an_app_is_launched_offscreen() {
  use std::os::unix::fs::PermissionsExt;

  let dir = test_dir("launch");
  fs::create_dir_all(dir.join("ui")).expect("the ui directory");
  fs::write(dir.join("ui/index.html"), HTML).expect("the page");
  fs::write(
    dir.join("web0.nt"),
    "name: demo\nid: org.web0.demo\nversion: 0.1.0\nui_dir: ui\n",
  )
  .expect("the manifest");
  // A client that says what it was given and leaves: the debugger never comes.
  let args = dir.join("args.txt");
  fs::write(
    dir.join("web0"),
    format!(
      "#!/bin/sh\nprintf '%s\\n' \"$@\" > '{}'\nexit 3\n",
      args.display()
    ),
  )
  .expect("the client");
  let mut perms = fs::metadata(dir.join("web0"))
    .expect("the client")
    .permissions();
  perms.set_mode(0o755);
  fs::set_permissions(dir.join("web0"), perms).expect("the mode");

  let app = App::open(&dir, None, "index.html", Size::new(640, 480)).expect("the app");
  let error = match Launch::app(app, Size::new(640, 480)) {
    Ok(_) => panic!("a client that leaves has no debugger"),
    Err(error) => error,
  };
  assert!(
    error.to_string().contains("before its debugger came"),
    "{error}"
  );
  let arg_li = fs::read_to_string(&args).expect("the arguments");
  for want in [
    "main.js",
    "--offscreen",
    "--remote-debugging-port=0",
    "--user-data-dir=",
    "--size=640x480",
  ] {
    assert!(arg_li.contains(want), "{arg_li} does not name {want}");
  }
  assert!(!dir.join("main.js").exists(), "the made script goes");
  fs::remove_dir_all(&dir).expect("the directory goes");
}

#[test]
fn the_run_command_line_is_checked() {
  // No browser, both browsers, an entry where the app is not: a wrong use.
  for arg_li in [
    vec!["run"],
    vec!["run", "a.nt"],
    vec!["run", "a.nt", "--chrome", "--app", "b"],
    vec!["run", "a.nt", "--chrome", "--entry", "b.js"],
    vec!["run", "a.nt", "b.nt", "--chrome"],
  ] {
    let output = bin(&arg_li);
    assert_eq!(output.status.code(), Some(2), "{arg_li:?}");
  }
  let output = bin(&["run", "--help"]);
  assert_eq!(output.status.code(), Some(0));
  assert!(String::from_utf8_lossy(&output.stdout).contains("--chrome"));
}

/// A page of the test: the app directory, its site and its scripts.
struct Fixture {
  dir: PathBuf,
}

impl Fixture {
  fn new(name: &str) -> Self {
    let dir = test_dir(name);
    fs::create_dir_all(dir.join("ui")).expect("the ui directory");
    fs::create_dir_all(dir.join("test")).expect("the test directory");
    fs::write(dir.join("ui/index.html"), HTML).expect("the page");
    fs::write(dir.join("ui/main.js"), MAIN_JS).expect("the module");
    Self { dir }
  }

  fn script(&self, name: &str, text: &str) -> PathBuf {
    let path = self.dir.join("test").join(name);
    fs::write(&path, text).expect("the script");
    path
  }

  fn out(&self, name: &str) -> PathBuf {
    let path = self.dir.join("out").join(name);
    fs::create_dir_all(&path).expect("the output directory");
    path
  }
}

impl Drop for Fixture {
  fn drop(&mut self) {
    let _ = fs::remove_dir_all(&self.dir);
  }
}

/// Everything under `from`, under `to`.
fn copy_dir(from: &Path, to: &Path) {
  fs::create_dir_all(to).expect("the directory of the copy");
  for entry in fs::read_dir(from).expect("the directory to copy") {
    let entry = entry.expect("an entry");
    let path = entry.path();
    let target = to.join(entry.file_name());
    if path.is_dir() {
      copy_dir(&path, &target);
    } else {
      fs::copy(&path, &target).expect("the file of the copy");
    }
  }
}

/// A directory of the test, taken once.
fn test_dir(name: &str) -> PathBuf {
  let stamp = SystemTime::now()
    .duration_since(UNIX_EPOCH)
    .expect("the clock after the epoch")
    .as_nanos();
  env::temp_dir().join(format!("web0-cdp-test-{}-{name}-{stamp}", process::id()))
}

fn run_script(script: &Path, out: &Path) -> Output {
  Command::new(env!("CARGO_BIN_EXE_web0-cdp"))
    .arg("run")
    .arg(script)
    .arg("--chrome")
    .arg("--out")
    .arg(out)
    .output()
    .expect("the binary runs")
}

fn spawn_script(script: &Path, out: &Path) -> Child {
  Command::new(env!("CARGO_BIN_EXE_web0-cdp"))
    .arg("run")
    .arg(script)
    .arg("--chrome")
    .arg("--out")
    .arg(out)
    .stdout(Stdio::piped())
    .stderr(Stdio::piped())
    .spawn()
    .expect("the binary runs")
}

fn bin(arg_li: &[&str]) -> Output {
  Command::new(env!("CARGO_BIN_EXE_web0-cdp"))
    .args(arg_li)
    .output()
    .expect("the binary runs")
}

/// A request to the server: the head of the answer, and its body.
fn get(addr: &str, path: &str) -> (String, String) {
  let mut stream = TcpStream::connect(addr).expect("the server");
  stream
    .set_read_timeout(Some(Duration::from_secs(5)))
    .expect("the wait");
  write!(stream, "GET {path} HTTP/1.1\r\nHost: {addr}\r\n\r\n").expect("the request");
  let mut text = String::new();
  stream.read_to_string(&mut text).expect("the answer");
  match text.split_once("\r\n\r\n") {
    Some((head, body)) => (head.to_owned(), body.to_owned()),
    None => (text, String::new()),
  }
}

/// The processes of this machine with `marker` on their command line.
#[cfg(unix)]
fn marker_pid_li(marker: &str) -> Vec<u32> {
  let output = Command::new("ps")
    .args(["-axo", "pid=,command="])
    .output()
    .expect("ps runs");
  String::from_utf8_lossy(&output.stdout)
    .lines()
    .filter(|line| line.contains(marker))
    .filter_map(|line| line.split_whitespace().next()?.parse().ok())
    .collect()
}

/// The browser of a run: the process with the debugger switch, not its
/// helpers.
#[cfg(unix)]
fn wait_marker(marker: &str, wait: Duration) -> Option<u32> {
  let deadline = Instant::now() + wait;
  loop {
    let output = Command::new("ps")
      .args(["-axo", "pid=,command="])
      .output()
      .expect("ps runs");
    let pid = String::from_utf8_lossy(&output.stdout)
      .lines()
      .filter(|line| line.contains(marker) && line.contains("--remote-debugging-port=0"))
      .find_map(|line| line.split_whitespace().next()?.parse().ok());
    if pid.is_some() {
      return pid;
    }
    if Instant::now() >= deadline {
      return None;
    }
    thread::sleep(Duration::from_millis(50));
  }
}

#[cfg(unix)]
fn assert_no_marker(marker: &str) {
  let deadline = Instant::now() + Duration::from_secs(5);
  loop {
    let pid_li = marker_pid_li(marker);
    let dir_li: Vec<PathBuf> = fs::read_dir(env::temp_dir())
      .expect("the temporary directory")
      .filter_map(|entry| entry.ok())
      .filter(|entry| entry.file_name().to_string_lossy().starts_with(marker))
      .map(|entry| entry.path())
      .collect();
    if pid_li.is_empty() && dir_li.is_empty() {
      return;
    }
    if Instant::now() >= deadline {
      panic!("left behind: {pid_li:?} {dir_li:?}");
    }
    thread::sleep(Duration::from_millis(50));
  }
}

/// Removes what a run with no sweep left under the temporary directory.
#[cfg(unix)]
fn sweep_marker(marker: &str) {
  for entry in fs::read_dir(env::temp_dir())
    .expect("the temporary directory")
    .filter_map(|entry| entry.ok())
    .filter(|entry| entry.file_name().to_string_lossy().starts_with(marker))
  {
    let _ = fs::remove_dir_all(entry.path());
  }
}

#[cfg(unix)]
fn assert_no_pid(marker: &str) {
  let deadline = Instant::now() + Duration::from_secs(5);
  loop {
    let pid_li = marker_pid_li(marker);
    if pid_li.is_empty() {
      return;
    }
    if Instant::now() >= deadline {
      panic!("left behind: {pid_li:?}");
    }
    thread::sleep(Duration::from_millis(50));
  }
}
