//! The client half of RFC 6455 over a stream that blocks: the handshake, the
//! frames, a message across several frames, a ping answered with a pong, a
//! close answered with a close. No TLS: a debugger listens on the loopback.

use std::io::{self, Read, Write};

use base64::{Engine, engine::general_purpose::STANDARD as BASE64};
use sha1::{Digest, Sha1};

use crate::error::{Error, Result};

/// A frame that goes on with the message started before it.
const OP_CONT: u8 = 0;

/// A text frame.
pub const OP_TEXT: u8 = 1;

/// A binary frame.
pub const OP_BINARY: u8 = 2;

/// A close frame: the last one of a socket.
pub const OP_CLOSE: u8 = 8;

/// A ping frame, answered with a pong of the same payload.
pub const OP_PING: u8 = 9;

/// The pong of a ping.
pub const OP_PONG: u8 = 10;

/// The most a length in seven bits says, and the most a control frame may be.
const LEN7_MAX: usize = 125;

/// The length field that names a length in the two bytes after it.
const LEN16: u8 = 126;

/// The length field that names a length in the eight bytes after it.
const LEN64: u8 = 127;

/// What the answer of the handshake hashes the key with, RFC 6455 §1.3.
const GUID: &str = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

/// The head of a frame at the most: two bytes, the length at the most eight,
/// the mask four.
const HEAD_MAX: usize = 14;

/// The head of an HTTP answer ends within this many bytes, an empty line.
pub(crate) const HTTP_HEAD_MAX: usize = 1 << 14;

/// The most a message may be, on the socket and on the pipe of `conn`
/// alike. The debugger is on the loopback and a message is JSON, a
/// screenshot in base64 included.
pub(crate) const MSG_MAX: usize = 1 << 30;

/// A payload goes out masked in blocks: a large one needs no buffer of its
/// own size, and a length that lies allocates little before the stream ends.
const BLOCK: usize = 1 << 14;

/// A message of the socket, put together from its frames.
#[derive(Debug, PartialEq, Eq)]
pub enum Msg {
  Text(String),
  Binary(Vec<u8>),
}

/// The opening handshake, RFC 6455 §4.1: the key is random, and the answer
/// carries the hash of it with the GUID.
pub fn handshake<S: Read + Write>(stream: &mut S, host: &str, path: &str) -> Result<()> {
  let mut nonce = [0u8; 16];
  nonce[..8].copy_from_slice(&fastrand::u64(..).to_ne_bytes());
  nonce[8..].copy_from_slice(&fastrand::u64(..).to_ne_bytes());
  let key = BASE64.encode(nonce);
  write!(
    stream,
    "GET {path} HTTP/1.1\r\nHost: {host}\r\nUpgrade: websocket\r\n\
     Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n\
     Sec-WebSocket-Version: 13\r\n\r\n"
  )?;
  stream.flush()?;
  let head = http_head_recv(stream)?;
  let (status, rest) = head
    .split_once("\r\n")
    .ok_or_else(|| ws("the answer of the handshake is one line"))?;
  if status.split(' ').nth(1) != Some("101") {
    return Err(ws(format!("the handshake is refused: {status}")));
  }
  if header(rest.split("\r\n"), "sec-websocket-accept") != Some(accept(key.as_bytes()).as_str()) {
    return Err(ws("the answer of the handshake does not hash the key"));
  }
  Ok(())
}

/// One frame with the fin bit, masked as a client has to mask, RFC 6455 §5.1.
pub fn send<S: Write>(stream: &mut S, op: u8, payload: &[u8]) -> Result<()> {
  let mut head = [0u8; HEAD_MAX];
  head[0] = 0x80 | op;
  let len = payload.len();
  // The length of the payload: in seven bits, in two bytes, in eight.
  let at = if len <= LEN7_MAX {
    head[1] = 0x80 | len as u8;
    2
  } else if let Ok(short) = u16::try_from(len) {
    head[1] = 0x80 | LEN16;
    head[2..4].copy_from_slice(&short.to_be_bytes());
    4
  } else {
    head[1] = 0x80 | LEN64;
    head[2..10].copy_from_slice(&(len as u64).to_be_bytes());
    10
  };
  let mask = fastrand::u32(..).to_ne_bytes();
  head[at..at + 4].copy_from_slice(&mask);
  stream.write_all(&head[..at + 4])?;
  let key = u64::from_ne_bytes([
    mask[0], mask[1], mask[2], mask[3], mask[0], mask[1], mask[2], mask[3],
  ]);
  let mut block = [0u8; BLOCK];
  for chunk in payload.chunks(BLOCK) {
    let part = &mut block[..chunk.len()];
    part.copy_from_slice(chunk);
    xor(part, key);
    stream.write_all(part)?;
  }
  Ok(())
}

/// The next message. A ping is answered with a pong on the way, a close with
/// a close, and that ends the socket with [`Error::Closed`].
pub fn recv<S: Read + Write>(stream: &mut S) -> Result<Msg> {
  let mut body: Option<(u8, Vec<u8>)> = None;
  loop {
    let (fin, op, mut frame) = frame_recv(stream)?;
    match op {
      OP_PING => send(stream, OP_PONG, &frame)?,
      OP_PONG => {}
      OP_CLOSE => {
        let _ = send(stream, OP_CLOSE, &frame);
        return Err(Error::Closed);
      }
      OP_TEXT | OP_BINARY => {
        if body.is_some() {
          return Err(ws("a message starts inside another"));
        }
        body = Some((op, frame));
      }
      OP_CONT => body
        .as_mut()
        .ok_or_else(|| ws("a frame goes on with no message before it"))?
        .1
        .append(&mut frame),
      _ => return Err(ws(format!("the opcode {op} is not of RFC 6455"))),
    }
    if fin && matches!(op, OP_TEXT | OP_BINARY | OP_CONT) {
      break;
    }
  }
  let (op, body) = body.ok_or_else(|| ws("no message came"))?;
  if op == OP_BINARY {
    return Ok(Msg::Binary(body));
  }
  Ok(Msg::Text(String::from_utf8(body)?))
}

/// What the server answers to the key of the handshake: the SHA-1 of the key
/// and the GUID, in base64. The example of RFC 6455 §1.3 turns
/// `dGhlIHNhbXBsZSBub25jZQ==` into `s3pPLMBiTxaQ9kYGzzhZRbK+xOo=`.
pub fn accept(key: &[u8]) -> String {
  let mut hasher = Sha1::new();
  hasher.update(key);
  hasher.update(GUID.as_bytes());
  BASE64.encode(hasher.finalize())
}

/// The value of a header in the lines after the status of an HTTP answer, by
/// its name whatever the case of it.
pub fn header<'a>(mut line_li: impl Iterator<Item = &'a str>, name: &str) -> Option<&'a str> {
  line_li.find_map(|line| {
    let (key, value) = line.split_once(':')?;
    key.trim().eq_ignore_ascii_case(name).then(|| value.trim())
  })
}

/// The head of an HTTP answer up to the empty line that ends it. A byte at a
/// time: what comes after it, a frame, stays in the stream.
fn http_head_recv<S: Read>(stream: &mut S) -> Result<String> {
  let mut head = Vec::with_capacity(256);
  let mut tail = [0u8; 4];
  loop {
    let mut byte = [0u8; 1];
    if stream.read(&mut byte)? == 0 {
      return Err(Error::Closed);
    }
    head.push(byte[0]);
    tail.rotate_left(1);
    tail[3] = byte[0];
    if &tail == b"\r\n\r\n" {
      head.truncate(head.len() - tail.len());
      return Ok(String::from_utf8(head)?);
    }
    if head.len() > HTTP_HEAD_MAX {
      return Err(ws("the head of the answer has no end"));
    }
  }
}

/// One frame: whether it is the last of its message, its opcode, its payload.
fn frame_recv<S: Read>(stream: &mut S) -> Result<(bool, u8, Vec<u8>)> {
  let mut head = [0u8; 2];
  read_exact(stream, &mut head)?;
  let fin = head[0] & 0x80 != 0;
  if head[0] & 0x70 != 0 {
    return Err(ws("a reserved bit is set"));
  }
  // A server never masks; a client goes away when one does.
  if head[1] & 0x80 != 0 {
    return Err(ws("a frame of the server is masked"));
  }
  let op = head[0] & 0x0f;
  let len = match head[1] & 0x7f {
    LEN16 => {
      let mut ext = [0u8; 2];
      read_exact(stream, &mut ext)?;
      u16::from_be_bytes(ext) as usize
    }
    LEN64 => {
      let mut ext = [0u8; 8];
      read_exact(stream, &mut ext)?;
      let long = u64::from_be_bytes(ext);
      if long > MSG_MAX as u64 {
        return Err(ws("a frame is longer than a message can be"));
      }
      long as usize
    }
    short => short as usize,
  };
  // A control frame is never in pieces and never longer than LEN7_MAX bytes.
  if op >= OP_CLOSE && (!fin || len > LEN7_MAX) {
    return Err(ws("a control frame is long or in pieces"));
  }
  let mut body = Vec::with_capacity(len.min(BLOCK));
  let mut rest = len;
  while rest != 0 {
    let at = body.len();
    body.resize(at + rest.min(BLOCK), 0);
    read_exact(stream, &mut body[at..])?;
    rest = len - body.len();
  }
  Ok((fin, op, body))
}

/// A read of exactly the buffer. The end of the stream is the debugger gone.
fn read_exact<S: Read>(stream: &mut S, buf: &mut [u8]) -> Result<()> {
  stream.read_exact(buf).map_err(|error| match error.kind() {
    io::ErrorKind::UnexpectedEof => Error::Closed,
    _ => Error::Io(error),
  })
}

/// The mask over the buffer: eight bytes at a time where they fit, the rest
/// one at a time.
fn xor(buf: &mut [u8], key: u64) {
  let (block_li, tail) = buf.as_chunks_mut::<8>();
  for block in block_li {
    *block = (u64::from_ne_bytes(*block) ^ key).to_ne_bytes();
  }
  let byte_li = key.to_ne_bytes();
  for (at, byte) in tail.iter_mut().enumerate() {
    *byte ^= byte_li[at & 3];
  }
}

/// An error of the socket.
fn ws(what: impl Into<Box<str>>) -> Error {
  Error::Ws(what.into())
}
