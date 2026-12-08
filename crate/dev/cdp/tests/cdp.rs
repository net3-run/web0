//! The client against the Chrome of this machine, headless, in a profile of
//! its own that goes with the test; the binary through what it comes out
//! with; the frames of the socket on a wire in memory. Where there is no
//! Chrome the tests say so and pass.

use std::{
  collections::VecDeque,
  env, fs,
  io::{self, Read, Write},
  mem,
  net::TcpListener,
  path::{Path, PathBuf},
  process::{self, Child, Command, Output, Stdio},
  thread,
  time::{Duration, Instant},
};
#[cfg(unix)]
use std::{
  os::fd::{AsRawFd, OwnedFd, RawFd},
  os::unix::process::CommandExt,
};

use sonic_rs::{JsonValueTrait, Value, json};
use web0_cdp::{
  Error,
  conn::{Client, Endpoint, Target, target_li_http},
  error::{EXIT_CONNECT, EXIT_THROW, EXIT_USAGE},
  socket::{self, Msg},
};

/// What a test waits for the debugger to come up, and for an event to come.
const WAIT: Duration = Duration::from_secs(10);

/// The first eight bytes of a PNG, RFC 2083 §5.2.
const PNG: [u8; 8] = [0x89, b'P', b'N', b'G', 0x0d, 0x0a, 0x1a, 0x0a];

/// Where a macOS keeps Chrome.
#[cfg(target_os = "macos")]
const CHROME: &str = "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome";

/// The names Chrome goes by in the `PATH` elsewhere.
const NAME_LI: [&str; 3] = ["google-chrome", "chromium", "chrome"];

/// Where Chrome reads the commands and writes the answers with
/// `--remote-debugging-pipe`.
#[cfg(unix)]
const FD_READ: RawFd = 3;

#[cfg(unix)]
const FD_WRITE: RawFd = 4;

/// `from` on `to` in a child about to exec, without close-on-exec. `dup2`
/// does nothing when both numbers are the same, and then the flag stays on
/// and the descriptor is gone at the exec.
///
/// # Safety
///
/// Only between the fork and the exec.
#[cfg(unix)]
unsafe fn dup_at(from: RawFd, to: RawFd) -> io::Result<()> {
  if from != to && unsafe { libc::dup2(from, to) } < 0 {
    return Err(io::Error::last_os_error());
  }
  // Close-on-exec is the only flag of a descriptor, so zero clears it.
  if unsafe { libc::fcntl(to, libc::F_SETFD, 0) } < 0 {
    return Err(io::Error::last_os_error());
  }
  Ok(())
}

#[test]
fn an_expression_comes_back_by_value() {
  let Some((_chrome, mut client, page, _base)) = debugger() else {
    no_chrome();
    return;
  };
  assert_eq!(
    client.evaluate(&page, "1 + 1").expect("the evaluation"),
    json!(2)
  );
  assert_eq!(
    client
      .evaluate(&page, "({a: [1, 2], b: null})")
      .expect("the object"),
    json!({"a": [1, 2], "b": null})
  );
  // A promise is waited for; what JSON has no hold for is its text, and what
  // is undefined is null.
  assert_eq!(
    client
      .evaluate(&page, "Promise.resolve(7)")
      .expect("the promise"),
    json!(7)
  );
  assert_eq!(
    client
      .evaluate(&page, "NaN")
      .expect("what JSON has no hold for"),
    json!("NaN")
  );
  assert!(
    client
      .evaluate(&page, "undefined")
      .expect("undefined")
      .is_null()
  );
}

#[test]
fn a_throw_is_an_error_of_its_own() {
  let Some((_chrome, mut client, page, _base)) = debugger() else {
    no_chrome();
    return;
  };
  let error = client.evaluate(&page, "nope.x").expect_err("the throw");
  let Error::Throw(text) = &error else {
    panic!("not a throw: {error:?}");
  };
  assert!(
    text.starts_with("ReferenceError: nope is not defined"),
    "{text}"
  );
  assert_eq!(error.code(), EXIT_THROW);
}

#[cfg(unix)]
#[test]
fn a_navigation_and_the_events_on_the_way() {
  let Some((_chrome, mut client, page, _base)) = debugger() else {
    no_chrome();
    return;
  };
  client
    .send(Some(&page), "Page.enable", Value::new_null())
    .expect("Page.enable");
  client
    .navigate(&page, "data:text/html,<title>x</title>")
    .expect("the navigation");
  let event = client
    .event_wait(Some(&page), "Page.loadEventFired", WAIT)
    .expect("the load");
  assert_eq!(event.method, "Page.loadEventFired");
  assert_eq!(
    client.evaluate(&page, "document.title").expect("the title"),
    json!("x")
  );
  // The events of the navigation on the way stayed, and they leave by their
  // method: the second ask finds none.
  let navigated_li = client.event_li("Page.frameNavigated");
  assert!(!navigated_li.is_empty());
  assert!(client.event_li("Page.frameNavigated").is_empty());
  assert!(!client.event_li("Page.frameStartedLoading").is_empty());
  // What does not come is an error of the time, and a command the debugger
  // does not know is a refusal.
  assert!(matches!(
    client.event_wait(
      Some(&page),
      "Page.loadEventFired",
      Duration::from_millis(200)
    ),
    Err(Error::Timeout(_, _))
  ));
  assert!(matches!(
    client.send(Some(&page), "No.such", Value::new_null()),
    Err(Error::Refused { .. })
  ));
  client.close().expect("the close");
}

#[test]
fn a_screenshot_is_a_png() {
  let Some((_chrome, mut client, page, _base)) = debugger() else {
    no_chrome();
    return;
  };
  let png = client.screenshot(&page).expect("the screenshot");
  assert_eq!(png[..8], PNG);
}

#[test]
fn the_targets_by_http_and_by_the_protocol() {
  let Some((_chrome, mut client, page, base)) = debugger() else {
    no_chrome();
    return;
  };
  let http_li = target_li_http(&base).expect("the targets over HTTP");
  let http = http_li
    .iter()
    .find(|target| target.id == page.id)
    .expect("the page is in /json/list");
  assert_eq!(http.kind, "page");
  let protocol_li = client.target_li().expect("the targets by the protocol");
  let protocol = protocol_li
    .iter()
    .find(|target| target.id == page.id)
    .expect("the page is in Target.getTargets");
  assert_eq!(
    (protocol.kind.as_str(), protocol.url.as_str()),
    ("page", http.url.as_str())
  );
}

#[cfg(unix)]
#[test]
fn the_pipe_of_the_debugger() {
  let Some(mut chrome) = Chrome::spawn(true) else {
    no_chrome();
    return;
  };
  let (write, read) = chrome.pipe_end.take().expect("the ends of the pipe");
  let mut client = Client::open(Endpoint::Pipe { write, read }).expect("the client on the pipe");
  let page = client.page().expect("a page");
  assert_eq!(
    client.evaluate(&page, "1 + 1").expect("the evaluation"),
    json!(2)
  );
}

#[test]
fn the_binary_comes_out_with_what_went_wrong() {
  let Some(mut chrome) = Chrome::spawn(false) else {
    no_chrome();
    return;
  };
  let Some(port) = chrome.port() else {
    panic!("the debugger did not come up");
  };
  let port = port.to_string();
  // A number is what was asked: on the standard output, with 0.
  let out = bin(&["--port", &port, "eval", "1 + 1"]);
  assert_eq!(
    (out.status.code(), out.stdout.as_slice()),
    (Some(0), b"2\n".as_slice())
  );
  // A throw is 4, with what the page threw on the standard error.
  let out = bin(&["--port", &port, "eval", "nope.x"]);
  assert_eq!(out.status.code(), Some(EXIT_THROW));
  assert!(String::from_utf8_lossy(&out.stderr).contains("the page threw: ReferenceError"));
  // A screenshot is a PNG in the file that was named.
  let dir = env::temp_dir().join(format!("web0-cdp-test-bin-{}", process::id()));
  fs::create_dir_all(&dir).expect("the directory of the test");
  let file = dir.join("shot.png");
  let out = bin(&[
    "--port",
    &port,
    "screenshot",
    file.to_str().expect("the path is text"),
  ]);
  assert_eq!(
    out.status.code(),
    Some(0),
    "{}",
    String::from_utf8_lossy(&out.stderr)
  );
  assert_eq!(fs::read(&file).expect("the file")[..8], PNG);
  fs::remove_dir_all(&dir).expect("the directory goes");
  // A wrong use is 2, and nothing listening is 3.
  assert_eq!(bin(&["eval", "1"]).status.code(), Some(EXIT_USAGE));
  assert_eq!(
    bin(&["--port", "x", "eval", "1"]).status.code(),
    Some(EXIT_USAGE)
  );
  let out = bin(&["--port", &closed_port().to_string(), "eval", "1"]);
  assert_eq!(out.status.code(), Some(EXIT_CONNECT));
}

#[test]
fn a_message_across_frames_with_a_ping_on_the_way() {
  let mut wire = Wire::default();
  wire.server_frame(false, socket::OP_TEXT, b"ab");
  wire.server_frame(true, socket::OP_PING, b"ka");
  // The opcode 0 goes on with the message before it.
  wire.server_frame(false, 0, b"cd");
  wire.server_frame(true, 0, b"ef");
  assert_eq!(
    socket::recv(&mut wire).expect("the message"),
    Msg::Text("abcdef".into())
  );
  // The ping got a pong with the payload of it.
  assert_eq!(
    wire.client_frame_li(),
    vec![(socket::OP_PONG, b"ka".to_vec())]
  );
}

#[test]
fn what_goes_out_is_masked_in_every_length() {
  let mut wire = Wire::default();
  // Seven bits of length, then two bytes, then eight.
  let long_li: Vec<u8> = (0..70_000).map(|n| (n % 251) as u8).collect();
  socket::send(&mut wire, socket::OP_TEXT, b"hello").expect("the send");
  socket::send(&mut wire, socket::OP_BINARY, &[7; 300]).expect("the send");
  socket::send(&mut wire, socket::OP_TEXT, &long_li).expect("the send");
  assert_eq!(
    wire.client_frame_li(),
    vec![
      (socket::OP_TEXT, b"hello".to_vec()),
      (socket::OP_BINARY, vec![7; 300]),
      (socket::OP_TEXT, long_li),
    ]
  );
}

#[test]
fn a_close_is_answered_and_ends_the_socket() {
  let mut wire = Wire::default();
  // 1000, a normal close, in two bytes.
  wire.server_frame(true, socket::OP_CLOSE, &[3, 232]);
  assert!(matches!(socket::recv(&mut wire), Err(Error::Closed)));
  assert_eq!(
    wire.client_frame_li(),
    vec![(socket::OP_CLOSE, vec![3, 232])]
  );
}

#[test]
fn a_frame_with_a_length_in_eight_bytes_comes_whole() {
  let mut wire = Wire::default();
  // The length is beyond what two bytes say, so the frame names it in eight.
  let long_li: Vec<u8> = (0..70_000).map(|n| (n % 241) as u8).collect();
  wire.server_frame(true, socket::OP_BINARY, &long_li);
  assert_eq!(
    socket::recv(&mut wire).expect("the message"),
    Msg::Binary(long_li)
  );
}

#[test]
fn what_is_not_of_rfc_6455_is_refused() {
  // A server never masks.
  let mut wire = Wire::default();
  wire.to_client.extend([0x81, 0x82, 0, 0, 0, 0, b'o', b'k']);
  assert!(matches!(socket::recv(&mut wire), Err(Error::Ws(_))));
  // A control frame is never in pieces.
  let mut wire = Wire::default();
  wire.server_frame(false, socket::OP_PING, b"k");
  assert!(matches!(socket::recv(&mut wire), Err(Error::Ws(_))));
  // A frame goes on with a message that never started.
  let mut wire = Wire::default();
  wire.server_frame(true, 0, b"orphan");
  assert!(matches!(socket::recv(&mut wire), Err(Error::Ws(_))));
  // A message starts inside another.
  let mut wire = Wire::default();
  wire.server_frame(false, socket::OP_TEXT, b"a");
  wire.server_frame(true, socket::OP_TEXT, b"b");
  assert!(matches!(socket::recv(&mut wire), Err(Error::Ws(_))));
  // The debugger is gone.
  let mut wire = Wire::default();
  assert!(matches!(socket::recv(&mut wire), Err(Error::Closed)));
}

#[test]
fn the_accept_is_the_example_of_rfc_6455() {
  assert_eq!(
    socket::accept(b"dGhlIHNhbXBsZSBub25jZQ=="),
    "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="
  );
}

#[test]
fn the_handshake_sends_a_key_and_takes_the_hash_of_it() {
  let mut shake = Shake::new(true);
  socket::handshake(&mut shake, "127.0.0.1:1", "/devtools/browser/x").expect("the handshake");
  let request = String::from_utf8(mem::take(&mut shake.request)).expect("the request is text");
  assert!(
    request.starts_with("GET /devtools/browser/x HTTP/1.1\r\nHost: 127.0.0.1:1\r\n"),
    "{request}"
  );
  // The key is 16 random bytes in base64, 24 characters.
  assert!(
    socket::header(request.split("\r\n"), "sec-websocket-key").is_some_and(|key| key.len() == 24)
  );
  // An answer that does not hash the key ends the handshake.
  let mut shake = Shake::new(false);
  assert!(matches!(
    socket::handshake(&mut shake, "127.0.0.1:1", "/"),
    Err(Error::Ws(_))
  ));
}

/// A debugger to talk to: the Chrome, a client on its browser level, its
/// first page, and where it listens over HTTP. None where there is no Chrome.
fn debugger() -> Option<(Chrome, Client, Target, String)> {
  let mut chrome = Chrome::spawn(false)?;
  let port = chrome.port()?;
  let base = format!("http://127.0.0.1:{port}");
  let mut client = Client::open(Endpoint::Http(base.clone().into())).ok()?;
  let page = client.page().ok()?;
  Some((chrome, client, page, base))
}

/// What a test says where it has no Chrome to run against.
fn no_chrome() {
  eprintln!("skip: no Chrome on this machine to run against");
}

/// A port of the loopback nothing listens on: one that was taken and let go.
fn closed_port() -> u16 {
  TcpListener::bind("127.0.0.1:0")
    .expect("a port")
    .local_addr()
    .expect("the address")
    .port()
}

/// What the binary came out with.
fn bin(arg_li: &[&str]) -> Output {
  Command::new(env!("CARGO_BIN_EXE_web0-cdp"))
    .args(arg_li)
    .output()
    .expect("the binary runs")
}

/// Where the Chrome of this machine is: `CHROME` in the environment first.
fn chrome_path() -> Option<PathBuf> {
  if let Some(path) = env::var_os("CHROME") {
    return Some(PathBuf::from(path));
  }
  #[cfg(target_os = "macos")]
  if Path::new(CHROME).exists() {
    return Some(PathBuf::from(CHROME));
  }
  let path = env::var_os("PATH")?;
  NAME_LI.iter().find_map(|name| {
    env::split_paths(&path)
      .map(|dir| dir.join(name))
      .find(|file| file.is_file())
  })
}

/// A headless Chrome with a debugger on it, in a profile of its own. It goes
/// with the test that made it.
struct Chrome {
  child: Child,
  dir: PathBuf,
  /// The two ends of `--remote-debugging-pipe` that stay here.
  #[cfg(unix)]
  pipe_end: Option<(OwnedFd, OwnedFd)>,
}

impl Chrome {
  /// A headless Chrome, its debugger on a port of the loopback, or on a pipe
  /// with `--remote-debugging-pipe`. None where there is no Chrome to run.
  fn spawn(pipe: bool) -> Option<Self> {
    let chrome = chrome_path()?;
    let dir = env::temp_dir().join(format!(
      "web0-cdp-test-{}-{}",
      process::id(),
      fastrand::u64(..)
    ));
    let mut cmd = Command::new(chrome);
    cmd
      .arg("--headless=new")
      .arg(if pipe {
        "--remote-debugging-pipe"
      } else {
        "--remote-debugging-port=0"
      })
      .arg(format!("--user-data-dir={}", dir.display()))
      .args([
        "--no-first-run",
        "--no-default-browser-check",
        "about:blank",
      ])
      .stdin(Stdio::null())
      .stdout(Stdio::null())
      .stderr(Stdio::null());
    #[cfg(not(unix))]
    let _ = pipe;
    #[cfg(unix)]
    let pipe_end = if pipe {
      let (to_chrome, to_here) = io::pipe().ok()?;
      let (from_here, from_chrome) = io::pipe().ok()?;
      // Chrome reads the first pipe on 3 and writes the second on 4.
      unsafe {
        cmd.pre_exec(move || {
          dup_at(to_chrome.as_raw_fd(), FD_READ)?;
          dup_at(from_chrome.as_raw_fd(), FD_WRITE)
        });
      }
      Some((to_here.into(), from_here.into()))
    } else {
      None
    };
    let child = cmd.spawn().ok()?;
    #[cfg(unix)]
    {
      Some(Self {
        child,
        dir,
        pipe_end,
      })
    }
    #[cfg(not(unix))]
    {
      Some(Self { child, dir })
    }
  }

  /// The port the debugger came up on, from the file Chrome writes for it.
  fn port(&mut self) -> Option<u16> {
    let file = self.dir.join("DevToolsActivePort");
    let deadline = Instant::now() + WAIT;
    while Instant::now() < deadline {
      // Chrome that went away is not coming up.
      if self.child.try_wait().ok().flatten().is_some() {
        return None;
      }
      if let Some(port) = fs::read_to_string(&file)
        .ok()
        .and_then(|text| text.lines().next().and_then(|line| line.parse().ok()))
      {
        return Some(port);
      }
      thread::sleep(Duration::from_millis(20));
    }
    None
  }
}

impl Drop for Chrome {
  fn drop(&mut self) {
    let _ = self.child.kill();
    let _ = self.child.wait();
    let _ = fs::remove_dir_all(&self.dir);
  }
}

/// A wire in memory: what is written for the server is what the client reads,
/// and what the client writes is there for the server.
#[derive(Default)]
struct Wire {
  to_client: VecDeque<u8>,
  from_client: Vec<u8>,
}

impl Read for Wire {
  fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
    let n = buf.len().min(self.to_client.len());
    for (slot, byte) in buf.iter_mut().zip(self.to_client.drain(..n)) {
      *slot = byte;
    }
    Ok(n)
  }
}

impl Write for Wire {
  fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
    self.from_client.extend_from_slice(buf);
    Ok(buf.len())
  }

  fn flush(&mut self) -> io::Result<()> {
    Ok(())
  }
}

impl Wire {
  /// A frame from the server, as a server sends it: never masked, with the
  /// length in seven bits, in two bytes or in eight, as it fits.
  fn server_frame(&mut self, fin: bool, op: u8, body: &[u8]) {
    let mut frame = vec![if fin { 0x80 | op } else { op }];
    match body.len() {
      len @ 0..=125 => frame.push(len as u8),
      len @ 126..=65_535 => {
        frame.push(126);
        frame.extend_from_slice(&(len as u16).to_be_bytes());
      }
      len => {
        frame.push(127);
        frame.extend_from_slice(&(len as u64).to_be_bytes());
      }
    }
    frame.extend_from_slice(body);
    self.to_client.extend(frame);
  }

  /// The frames the client sent so far, as a server reads them: the opcode
  /// and what the mask hid.
  fn client_frame_li(&mut self) -> Vec<(u8, Vec<u8>)> {
    let li = mem::take(&mut self.from_client);
    let mut frame_li = Vec::new();
    let mut at = 0;
    while at < li.len() {
      // A client ends every frame it sends, and masks every one.
      assert_ne!(li[at] & 0x80, 0, "the fin bit");
      assert_ne!(li[at + 1] & 0x80, 0, "the mask bit");
      let (op, len7) = (li[at] & 0x0f, (li[at + 1] & 0x7f) as usize);
      let (mut len, mut head) = (len7, 2);
      if len7 == 126 {
        len = u16::from_be_bytes([li[at + 2], li[at + 3]]) as usize;
        head = 4;
      } else if len7 == 127 {
        len = u64::from_be_bytes(li[at + 2..at + 10].try_into().expect("eight bytes")) as usize;
        head = 10;
      }
      let mask = &li[at + head..at + head + 4];
      let body = li[at + head + 4..at + head + 4 + len]
        .iter()
        .zip(0..)
        .map(|(byte, at)| byte ^ mask[at % 4])
        .collect();
      frame_li.push((op, body));
      at += head + 4 + len;
    }
    frame_li
  }
}

/// A server of the handshake in memory: it answers once the request is
/// whole, with the accept of the key that came or with something else.
struct Shake {
  honest: bool,
  request: Vec<u8>,
  reply: Vec<u8>,
}

impl Shake {
  fn new(honest: bool) -> Self {
    Self {
      honest,
      request: Vec::new(),
      reply: Vec::new(),
    }
  }
}

impl Write for Shake {
  fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
    self.request.extend_from_slice(buf);
    if self.request.ends_with(b"\r\n\r\n") && self.reply.is_empty() {
      let head = String::from_utf8_lossy(&self.request);
      let key = socket::header(head.split("\r\n"), "sec-websocket-key").unwrap_or_default();
      let accept = if self.honest {
        socket::accept(key.as_bytes())
      } else {
        "not the hash".to_owned()
      };
      self.reply.extend_from_slice(
        format!(
          "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n\
           Connection: Upgrade\r\nSec-WebSocket-Accept: {accept}\r\n\r\n"
        )
        .as_bytes(),
      );
    }
    Ok(buf.len())
  }

  fn flush(&mut self) -> io::Result<()> {
    Ok(())
  }
}

impl Read for Shake {
  fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
    let n = buf.len().min(self.reply.len());
    let rest = self.reply.split_off(n);
    buf[..n].copy_from_slice(&self.reply);
    self.reply = rest;
    Ok(n)
  }
}
