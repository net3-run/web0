//! The connection to a debugger: where it listens, the wire under the
//! messages, and the client that sends a command and waits for its reply.

#[cfg(unix)]
use std::fs::File;
#[cfg(unix)]
use std::os::fd::{AsRawFd, OwnedFd, RawFd};
use std::{
  collections::VecDeque,
  io::{self, BufRead, BufReader, Read, Write},
  net::TcpStream,
  str,
  time::{Duration, Instant},
};

use sonic_rs::{JsonContainerTrait, JsonValueMutTrait, JsonValueTrait, Object, Value};

use crate::{
  error::{Error, Result},
  socket::{self, Msg},
};

/// The events kept at the most; past it the oldest go.
const EVENT_MAX: usize = 4096;

/// The body of an HTTP answer comes in blocks, so that a length that lies
/// allocates little before the connection ends.
const BODY_FIRST: usize = 1 << 16;

/// Where a debugger listens.
pub enum Endpoint {
  /// `http://<host>:<port>`: the browser level, on the WebSocket that
  /// `/json/version` names.
  Http(Box<str>),
  /// The pipe of `--remote-debugging-pipe`: the debugger reads the first
  /// descriptor and writes the second. A message is JSON ended by a NUL.
  #[cfg(unix)]
  Pipe { write: OwnedFd, read: OwnedFd },
}

/// A target as the debugger names it, a page most of the time.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TargetInfo {
  pub id: String,
  /// `page`, `iframe`, `worker`, ...
  pub kind: String,
}

impl TargetInfo {
  /// The target in an item of `/json/list`, under `id`, or in one of
  /// `Target.getTargets`, under `targetId`.
  pub(crate) fn of(value: &Value, key: &str) -> Option<Self> {
    Some(Self {
      id: value.get(key)?.as_str()?.into(),
      kind: value.get("type")?.as_str()?.into(),
    })
  }
}

/// A target the client is attached to: a command sent with it carries the
/// session, and the session is the client's to keep.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Target {
  pub id: String,
  pub(crate) session_id: String,
}

/// An event of the debugger, with the session it came for when it came for one.
#[derive(Debug, Clone, PartialEq)]
pub struct Event {
  pub method: String,
  pub param: Value,
  pub session_id: Option<String>,
}

/// The client of a debugger: one thread, a command at a time. The events that
/// come while a reply is waited for are kept, [`Client::event_li`] hands them
/// over.
pub struct Client {
  wire: Wire,
  /// The id of the next command; the reply carries it back.
  next_id: u64,
  /// The events so far, the oldest first.
  event_li: VecDeque<Event>,
}

/// The wire under the messages.
enum Wire {
  Ws(TcpStream),
  #[cfg(unix)]
  Pipe {
    write: File,
    read: BufReader<File>,
  },
}

impl Wire {
  /// A message, JSON as it is.
  fn send(&mut self, text: &str) -> Result<()> {
    match self {
      Self::Ws(stream) => socket::send(stream, socket::OP_TEXT, text.as_bytes()),
      #[cfg(unix)]
      Self::Pipe { write, .. } => {
        write.write_all(text.as_bytes())?;
        write.write_all(&[0])?;
        Ok(())
      }
    }
  }

  /// The next message, or [`Error::Closed`] when the debugger is gone.
  fn recv(&mut self) -> Result<String> {
    match self {
      Self::Ws(stream) => match socket::recv(stream)? {
        Msg::Text(text) => Ok(text),
        Msg::Binary(_) => Err(Error::Ws("a message of the debugger is not text".into())),
      },
      #[cfg(unix)]
      Self::Pipe { read, .. } => {
        let mut text = Vec::new();
        // The same cap as a frame of the socket: a message that never ends
        // grows the buffer no further.
        let read = read
          .by_ref()
          .take(socket::MSG_MAX as u64 + 1)
          .read_until(0, &mut text)?;
        if read == 0 {
          return Err(Error::Closed);
        }
        // The NUL ends the message; a message past the cap has none, the
        // debugger gone midway ends the read before the cap.
        if text.pop() != Some(0) {
          if read > socket::MSG_MAX {
            return Err(Error::Ws(
              "a message on the pipe is longer than a message can be".into(),
            ));
          }
          return Err(Error::Closed);
        }
        Ok(String::from_utf8(text)?)
      }
    }
  }

  /// The end of the socket, said to the debugger where the wire has a word for it.
  fn close(&mut self) -> Result<()> {
    match self {
      Self::Ws(stream) => socket::send(stream, socket::OP_CLOSE, &[]),
      #[cfg(unix)]
      Self::Pipe { .. } => Ok(()),
    }
  }

  /// The descriptor to wait on, where the platform has `poll(2)`.
  #[cfg(unix)]
  fn fd(&self) -> RawFd {
    match self {
      Self::Ws(stream) => stream.as_raw_fd(),
      Self::Pipe { read, .. } => read.get_ref().as_raw_fd(),
    }
  }

  /// How long a read of the wire waits, where the socket is the only wire.
  #[cfg(not(unix))]
  fn set_read_timeout(&mut self, timeout: Option<Duration>) -> Result<()> {
    let Self::Ws(stream) = self;
    Ok(stream.set_read_timeout(timeout)?)
  }

  /// Whether a whole message sits in the buffer of the pipe already: the NUL
  /// ends it, and JSON text has no raw NUL. A poll on the descriptor would
  /// not see it. A message with no end yet is none: the wait for the rest of
  /// it keeps the time of the caller.
  #[cfg(unix)]
  fn buffered(&self) -> bool {
    match self {
      Self::Ws(_) => false,
      Self::Pipe { read, .. } => read.buffer().contains(&0),
    }
  }
}

impl Client {
  /// The client of a debugger: over HTTP and over a pipe alike, the browser
  /// level.
  pub fn open(endpoint: Endpoint) -> Result<Self> {
    let wire = match endpoint {
      Endpoint::Http(base) => {
        let version: Value = sonic_rs::from_str(&http_get(&base, "/json/version")?)?;
        let ws = text(&version, "webSocketDebuggerUrl");
        // The path keeps its first slash: `split_at` cuts where it starts.
        let (host, path) = ws
          .strip_prefix("ws://")
          .and_then(|rest| rest.find('/').map(|at| rest.split_at(at)))
          .ok_or_else(|| {
            Error::Connect(format!("the debugger names no WebSocket, but {ws}").into())
          })?;
        let mut stream = TcpStream::connect(host)
          .map_err(|error| Error::Connect(format!("{host}: {error}").into()))?;
        socket::handshake(&mut stream, host, path)
          .map_err(|error| Error::Connect(format!("{host}: {error}").into()))?;
        Wire::Ws(stream)
      }
      #[cfg(unix)]
      Endpoint::Pipe { write, read } => Wire::Pipe {
        write: File::from(write),
        read: BufReader::new(File::from(read)),
      },
    };
    Ok(Self {
      wire,
      next_id: 1,
      event_li: VecDeque::new(),
    })
  }

  /// A command, and what its reply came to, `result`. The events on the way
  /// are kept: nothing else waits for anything. A command sent with a target
  /// carries the session of the target.
  pub fn send(&mut self, target: Option<&Target>, method: &str, param: Value) -> Result<Value> {
    let id = self.next_id;
    self.next_id += 1;
    let mut msg = Object::with_capacity(4);
    msg.insert("id", id);
    msg.insert("method", method);
    if !param.is_null() {
      msg.insert("params", param);
    }
    if let Some(target) = target {
      msg.insert("sessionId", target.session_id.as_str());
    }
    self.wire.send(&sonic_rs::to_string(&msg)?)?;
    loop {
      let msg: Value = sonic_rs::from_str(&self.wire.recv()?)?;
      if msg.get("id").and_then(Value::as_u64) == Some(id) {
        return Self::reply(method, msg);
      }
      self.event_push(msg);
    }
  }

  /// The events of a method that came so far, the oldest first. They leave
  /// the client; the rest stays.
  pub fn event_li(&mut self, method: &str) -> Vec<Event> {
    self.event_take(None, method)
  }

  /// The next event of a method: one that came already, else what comes
  /// within the time. A target narrows it to the session of the target.
  pub fn event_wait(
    &mut self,
    target: Option<&Target>,
    method: &str,
    timeout: Duration,
  ) -> Result<Event> {
    let mut hit_li = self.event_take(target, method);
    if !hit_li.is_empty() {
      // The others of the method go back in front, in their order.
      for event in hit_li.split_off(1).into_iter().rev() {
        self.event_li.push_front(event);
      }
      return Ok(hit_li.swap_remove(0));
    }
    let deadline = Instant::now() + timeout;
    while let Some(msg) = self.msg_by(deadline)? {
      // A reply is for the command that waits for it, which is none here:
      // what has no method is not an event either, both are left alone.
      if msg.get("id").is_some() || msg.get("method").is_none() {
        continue;
      }
      let event = Event::of(msg);
      let of_target =
        target.is_none_or(|t| event.session_id.as_deref() == Some(t.session_id.as_str()));
      if event.method == method && of_target {
        return Ok(event);
      }
      self.event_keep(event);
    }
    Err(Error::Timeout(method.into(), timeout.as_millis() as u64))
  }

  /// The next message of the debugger, until the deadline; none where the
  /// time is over.
  #[cfg(unix)]
  fn msg_by(&mut self, deadline: Instant) -> Result<Option<Value>> {
    // The buffer of the pipe may hold a message the descriptor says nothing
    // of; the poll is for what is not in it yet.
    if !self.wire.buffered() && !ready(self.wire.fd(), deadline)? {
      return Ok(None);
    }
    Ok(Some(sonic_rs::from_str(&self.wire.recv()?)?))
  }

  /// The next message of the debugger, until the deadline; none where the
  /// time is over. Without `poll(2)` the wait of the socket is its own.
  #[cfg(not(unix))]
  fn msg_by(&mut self, deadline: Instant) -> Result<Option<Value>> {
    let left = deadline.saturating_duration_since(Instant::now());
    if left.is_zero() {
      return Ok(None);
    }
    self.wire.set_read_timeout(Some(left))?;
    let text = match self.wire.recv() {
      Ok(text) => Some(text),
      Err(Error::Io(error))
        if matches!(
          error.kind(),
          io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut
        ) =>
      {
        None
      }
      Err(error) => return Err(error),
    };
    self.wire.set_read_timeout(None)?;
    Ok(text.map(|text| sonic_rs::from_str(&text)).transpose()?)
  }

  /// One pass over the events: those of the method leave, the rest stays. A
  /// target narrows it to the session of the target.
  fn event_take(&mut self, target: Option<&Target>, method: &str) -> Vec<Event> {
    let mut hit_li = Vec::new();
    let mut rest = VecDeque::with_capacity(self.event_li.len());
    for event in self.event_li.drain(..) {
      let of_target =
        target.is_none_or(|t| event.session_id.as_deref() == Some(t.session_id.as_str()));
      if event.method == method && of_target {
        hit_li.push(event);
      } else {
        rest.push_back(event);
      }
    }
    self.event_li = rest;
    hit_li
  }

  /// The end of the connection, said to the debugger where it has a word for it.
  pub fn close(mut self) -> Result<()> {
    self.wire.close()
  }

  /// What a reply came to: `result`, or the refusal of the debugger.
  fn reply(method: &str, mut msg: Value) -> Result<Value> {
    let Some(object) = msg.as_object_mut() else {
      return Err(Error::Ws(
        format!("the reply of {method} is not an object").into(),
      ));
    };
    if let Some(error) = object.get(&"error") {
      return Err(Error::Refused {
        method: method.into(),
        message: text(error, "message").into(),
      });
    }
    Ok(object.remove(&"result").unwrap_or(Value::new_null()))
  }

  /// An event that came while something else was waited for.
  fn event_push(&mut self, msg: Value) {
    if msg.get("id").is_some() {
      return;
    }
    self.event_keep(Event::of(msg));
  }

  fn event_keep(&mut self, event: Event) {
    if self.event_li.len() == EVENT_MAX {
      self.event_li.pop_front();
    }
    self.event_li.push_back(event);
  }
}

impl Event {
  /// The event in a message of the debugger; what has no method is none.
  fn of(mut msg: Value) -> Self {
    let method = msg
      .get("method")
      .and_then(Value::as_str)
      .unwrap_or_default()
      .to_owned();
    let Some(object) = msg.as_object_mut() else {
      return Self {
        method,
        param: Value::new_null(),
        session_id: None,
      };
    };
    Self {
      method,
      param: object.remove(&"params").unwrap_or(Value::new_null()),
      session_id: object
        .remove(&"sessionId")
        .and_then(|value| value.as_str().map(str::to_owned)),
    }
  }
}

/// The targets of a debugger over HTTP, what `/json/list` answers. A page of
/// them is reached on the WebSocket the debugger names with it.
pub fn target_li_http(base: &str) -> Result<Vec<TargetInfo>> {
  let value: Value = sonic_rs::from_str(&http_get(base, "/json/list")?)?;
  Ok(
    value
      .as_array()
      .into_iter()
      .flatten()
      .filter_map(|item| TargetInfo::of(item, "id"))
      .collect(),
  )
}

/// The most the body of an HTTP answer may be long: a list of targets is
/// small, and a debugger keeps the connection open, so nothing waits for its end.
const HTTP_BODY_MAX: usize = 1 << 24;

/// `GET path` of a debugger over HTTP, the body of the answer. A debugger on
/// the loopback is plain HTTP/1.1; it says how long the body is and keeps the
/// connection, so nothing here waits for the connection to end.
fn http_get(base: &str, path: &str) -> Result<String> {
  let host = base
    .strip_prefix("http://")
    .filter(|host| !host.is_empty() && !host.contains('/'))
    .ok_or_else(|| {
      Error::Usage(format!("the endpoint is http://<host>:<port>, not {base}").into())
    })?;
  let stream =
    TcpStream::connect(host).map_err(|error| Error::Connect(format!("{base}: {error}").into()))?;
  let mut write = stream.try_clone()?;
  let mut read = BufReader::new(stream);
  write!(write, "GET {path} HTTP/1.1\r\nHost: {host}\r\n\r\n")?;
  let head = http_head(&mut read)?;
  let mut line_li = head.split("\r\n");
  let status = line_li.next().unwrap_or_default();
  if status.split(' ').nth(1) != Some("200") {
    return Err(Error::Connect(
      format!("{base}{path} answers {status}").into(),
    ));
  }
  let len_li =
    socket::header(line_li.clone(), "content-length").and_then(|len| len.parse::<usize>().ok());
  let chunked = socket::header(line_li, "transfer-encoding")
    .is_some_and(|value| value.eq_ignore_ascii_case("chunked"));
  let what = format!("{base}{path}");
  if chunked {
    return dechunk(&mut read, &what);
  }
  let mut raw = Vec::new();
  // The body is as long as the head says, in blocks: a length that lies
  // allocates little before the connection ends. Without a length it is what
  // the connection gives before it ends.
  match len_li {
    Some(len) if len <= HTTP_BODY_MAX => {
      while raw.len() < len {
        let at = raw.len();
        raw.resize(at + (len - at).min(BODY_FIRST), 0);
        if read.read(&mut raw[at..])? == 0 {
          raw.truncate(at);
          break;
        }
      }
    }
    Some(_) => return Err(too_long(&what)),
    None => {
      read.take(HTTP_BODY_MAX as u64 + 1).read_to_end(&mut raw)?;
      if raw.len() > HTTP_BODY_MAX {
        return Err(too_long(&what));
      }
    }
  }
  Ok(String::from_utf8(raw)?)
}

/// The answer of an HTTP endpoint is longer than a client reads.
fn too_long(what: &str) -> Error {
  Error::Connect(format!("{what} is too long").into())
}

/// Whether a descriptor has something to read before a time is over.
#[cfg(unix)]
fn ready(fd: RawFd, deadline: Instant) -> Result<bool> {
  let mut poll = libc::pollfd {
    fd,
    events: libc::POLLIN,
    revents: 0,
  };
  // A signal cuts the wait short; the wait goes on with what is left.
  loop {
    let left = deadline.saturating_duration_since(Instant::now());
    let code = unsafe { libc::poll(&mut poll, 1, left.as_millis().min(i32::MAX as u128) as i32) };
    if code == 0 {
      return Ok(false);
    }
    if code > 0 {
      return Ok(true);
    }
    let error = io::Error::last_os_error();
    if error.kind() != io::ErrorKind::Interrupted {
      return Err(Error::Io(error));
    }
  }
}

/// The head of an HTTP answer: the lines before the empty one, the status
/// the first of them.
fn http_head<S: BufRead>(read: &mut S) -> Result<String> {
  let mut head = String::new();
  loop {
    let mut line = String::new();
    if read.read_line(&mut line)? == 0 {
      return Err(Error::Closed);
    }
    if line.trim_end().is_empty() {
      return Ok(head);
    }
    head.push_str(&line);
    if head.len() > socket::HTTP_HEAD_MAX {
      return Err(Error::Ws("the head of an HTTP answer has no end".into()));
    }
  }
}

/// The body of a chunked answer, RFC 9112 §7.1: a size in hex, the bytes, an
/// empty line, and a size of zero at the end. The whole of it stays within
/// `HTTP_BODY_MAX`, as the other bodies do.
fn dechunk<S: BufRead>(read: &mut S, what: &str) -> Result<String> {
  let mut raw = Vec::new();
  loop {
    let mut line = String::new();
    if read.read_line(&mut line)? == 0 {
      return Err(Error::Closed);
    }
    let len = usize::from_str_radix(line.trim().split(';').next().unwrap_or_default(), 16)
      .map_err(|_| Error::Ws("a chunked answer has no size".into()))?;
    if len == 0 {
      return Ok(String::from_utf8(raw)?);
    }
    // The cap on the body so far is what a chunk may add: no sum to overflow.
    if len > HTTP_BODY_MAX - raw.len() {
      return Err(too_long(what));
    }
    let at = raw.len();
    raw.resize(at + len, 0);
    read.read_exact(&mut raw[at..])?;
    read.read_exact(&mut [0u8; 2])?;
  }
}

/// A string of an object, empty where there is none.
fn text<'a>(value: &'a Value, key: &str) -> &'a str {
  value.get(key).and_then(Value::as_str).unwrap_or_default()
}
