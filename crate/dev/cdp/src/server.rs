//! A static server on the loopback: the files of an app for Chrome, which
//! cannot load an ES module over `file://` and has no `app://` of its own.
//!
//! It serves `GET` and `HEAD` from one directory, one request a connection,
//! and goes with the [`Server`] value.

use std::{
  fs,
  io::{self, Read, Write},
  net::{SocketAddr, TcpListener, TcpStream},
  path::{Path, PathBuf},
  str,
  sync::{
    Arc,
    atomic::{AtomicBool, Ordering},
  },
  thread::{self, JoinHandle},
  time::Duration,
};

use crate::Result;

/// The head of a request no longer than this; a request that carries more is
/// no request of a browser.
const HEAD_MAX: usize = 16 << 10;

/// How long a connection may take to say what it wants.
const READ_WAIT: Duration = Duration::from_secs(5);

/// How long the loop waits before it looks at the stop flag again.
const TICK: Duration = Duration::from_millis(10);

/// The files of a directory over HTTP, on a port of the loopback taken when
/// it opens. The thread of it goes with the value.
pub struct Server {
  addr: SocketAddr,
  stop: Arc<AtomicBool>,
  thread: Option<JoinHandle<()>>,
}

impl Server {
  pub fn open(root: &Path) -> Result<Self> {
    let listener = TcpListener::bind(("127.0.0.1", 0))?;
    listener.set_nonblocking(true)?;
    let addr = listener.local_addr()?;
    let stop = Arc::new(AtomicBool::new(false));
    let root = Arc::new(root.to_path_buf());
    let flag = Arc::clone(&stop);
    let thread = thread::spawn(move || serve(&listener, &root, &flag));
    Ok(Self {
      addr,
      stop,
      thread: Some(thread),
    })
  }

  /// `http://127.0.0.1:<port>`, the site root.
  pub fn base(&self) -> String {
    format!("http://{}", self.addr)
  }
}

impl Drop for Server {
  fn drop(&mut self) {
    self.stop.store(true, Ordering::Relaxed);
    if let Some(thread) = self.thread.take() {
      let _ = thread.join();
    }
  }
}

fn serve(listener: &TcpListener, root: &Path, stop: &AtomicBool) {
  while !stop.load(Ordering::Relaxed) {
    match listener.accept() {
      Ok((mut stream, _)) => {
        let _ = answer(&mut stream, root);
      }
      Err(error) if error.kind() == io::ErrorKind::WouldBlock => thread::sleep(TICK),
      Err(_) => return,
    }
  }
}

fn answer(stream: &mut TcpStream, root: &Path) -> io::Result<()> {
  // The listener waits on its own; a connection is read to its end.
  stream.set_nonblocking(false)?;
  stream.set_read_timeout(Some(READ_WAIT))?;
  let Some(head) = read_head(stream)? else {
    return status(stream, 400, "bad request");
  };
  let mut line_li = head.split("\r\n");
  let mut part_li = line_li.next().unwrap_or_default().split(' ');
  let (Some(method), Some(target)) = (part_li.next(), part_li.next()) else {
    return status(stream, 400, "bad request");
  };
  if method != "GET" && method != "HEAD" {
    return status(stream, 405, "only GET and HEAD");
  }
  let target = target.split(['?', '#']).next().unwrap_or_default();
  let Some(file) = file_of(root, target) else {
    return status(stream, 404, "not found");
  };
  let Ok(body) = fs::read(&file) else {
    return status(stream, 404, "not found");
  };
  let head = format!(
    "HTTP/1.1 200 OK\r\nContent-Type: {}\r\nContent-Length: {}\r\n\
     Cache-Control: no-store\r\nConnection: close\r\n\r\n",
    mime(&file),
    body.len()
  );
  stream.write_all(head.as_bytes())?;
  if method == "GET" {
    stream.write_all(&body)?;
  }
  stream.flush()
}

fn status(stream: &mut TcpStream, code: u16, text: &str) -> io::Result<()> {
  let head = format!(
    "HTTP/1.1 {code} {text}\r\nContent-Type: text/plain; charset=utf-8\r\n\
     Content-Length: {}\r\nConnection: close\r\n\r\n{text}",
    text.len()
  );
  stream.write_all(head.as_bytes())?;
  stream.flush()
}

/// The head of a request: the lines before the empty one. None where the
/// connection has none, or it is not text.
fn read_head(stream: &mut TcpStream) -> io::Result<Option<String>> {
  let mut buf = vec![0; HEAD_MAX];
  let mut len = 0;
  loop {
    if len == HEAD_MAX {
      return Ok(None);
    }
    let n = stream.read(&mut buf[len..])?;
    if n == 0 {
      return Ok(None);
    }
    // A head may end across two reads: the scan starts where the last one
    // began, three bytes before it.
    let from = len.saturating_sub(3);
    len += n;
    if let Some(at) = buf[from..len]
      .windows(4)
      .position(|tail| tail == b"\r\n\r\n")
    {
      let end = from + at;
      return Ok(str::from_utf8(&buf[..end]).ok().map(str::to_owned));
    }
  }
}

/// The file a URL path names under the root: a path with no `..` and no root
/// of its own. An empty path, or a directory, is its `index.html`.
fn file_of(root: &Path, target: &str) -> Option<PathBuf> {
  let path = decode(target)?;
  let mut file = root.to_path_buf();
  let mut any = false;
  for part in path.split('/') {
    match part {
      "" => {}
      "." | ".." => return None,
      part => {
        file.push(part);
        any = true;
      }
    }
  }
  if !any || file.is_dir() {
    file.push("index.html");
  }
  Some(file)
}

/// `%20` and its kin, RFC 3986 §2.1.
fn decode(text: &str) -> Option<String> {
  let raw = text.as_bytes();
  let mut out = Vec::with_capacity(raw.len());
  let mut at = 0;
  while let Some(&byte) = raw.get(at) {
    if byte == b'%' {
      let high = hex(*raw.get(at + 1)?)?;
      let low = hex(*raw.get(at + 2)?)?;
      out.push(high << 4 | low);
      at += 3;
    } else {
      out.push(byte);
      at += 1;
    }
  }
  String::from_utf8(out).ok()
}

fn hex(byte: u8) -> Option<u8> {
  match byte {
    b'0'..=b'9' => Some(byte - b'0'),
    b'a'..=b'f' => Some(byte - b'a' + 10),
    b'A'..=b'F' => Some(byte - b'A' + 10),
    _ => None,
  }
}

/// The type of a file, by its suffix: a browser reads a module only when the
/// type is a script.
fn mime(file: &Path) -> &'static str {
  let suffix = file
    .extension()
    .and_then(|suffix| suffix.to_str())
    .map(str::to_ascii_lowercase);
  match suffix.as_deref() {
    Some("html" | "htm") => "text/html; charset=utf-8",
    Some("js" | "mjs") => "text/javascript; charset=utf-8",
    Some("css") => "text/css; charset=utf-8",
    Some("json") => "application/json",
    Some("svg") => "image/svg+xml",
    Some("png") => "image/png",
    Some("jpg" | "jpeg") => "image/jpeg",
    Some("gif") => "image/gif",
    Some("webp") => "image/webp",
    Some("ico") => "image/x-icon",
    Some("woff") => "font/woff",
    Some("woff2") => "font/woff2",
    Some("ttf") => "font/ttf",
    Some("wasm") => "application/wasm",
    Some("txt" | "map") => "text/plain; charset=utf-8",
    _ => "application/octet-stream",
  }
}
