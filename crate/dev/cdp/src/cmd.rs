//! The commands a script of visual tests needs, as methods of the client: the
//! parameters are built here, the rest of the protocol goes through
//! [`Client::send`].

use base64::{Engine, engine::general_purpose::STANDARD as BASE64};
use sonic_rs::{JsonContainerTrait, JsonValueMutTrait, JsonValueTrait, Value, json};

use crate::{
  Result,
  conn::{Client, Target, TargetInfo},
  error::Error,
};

/// What the debugger calls a page.
const PAGE: &str = "page";

impl Client {
  /// Attaches to a target: what is sent with it, and what it tells, runs over
  /// the connection of the client.
  pub fn attach(&mut self, id: &str) -> Result<Target> {
    let reply = self.send(
      None,
      "Target.attachToTarget",
      json!({"targetId": id, "flatten": true}),
    )?;
    let session_id = reply
      .get("sessionId")
      .and_then(Value::as_str)
      .ok_or_else(|| Error::Ws("Target.attachToTarget answers with no session".into()))?;
    Ok(Target {
      id: id.into(),
      session_id: session_id.into(),
    })
  }

  /// The targets of the debugger, as `Target.getTargets` names them.
  pub fn target_li(&mut self) -> Result<Vec<TargetInfo>> {
    let reply = self.send(None, "Target.getTargets", Value::new_null())?;
    Ok(
      reply
        .get("targetInfos")
        .and_then(Value::as_array)
        .into_iter()
        .flatten()
        .filter_map(|item| TargetInfo::of(item, "targetId"))
        .collect(),
    )
  }

  /// A new page on a URL, attached.
  pub fn page_new(&mut self, url: &str) -> Result<Target> {
    let reply = self.send(None, "Target.createTarget", json!({"url": url}))?;
    let id = reply
      .get("targetId")
      .and_then(Value::as_str)
      .ok_or_else(|| Error::Ws("Target.createTarget answers with no target".into()))?;
    self.attach(id)
  }

  /// The first page of the debugger, attached. With no page there is one
  /// made, on `about:blank`.
  pub fn page(&mut self) -> Result<Target> {
    match self
      .target_li()?
      .into_iter()
      .find(|target| target.kind == PAGE)
    {
      Some(target) => self.attach(&target.id),
      None => self.page_new("about:blank"),
    }
  }

  /// Loads a URL in a frame of the target. The navigation has started, not ended.
  pub fn navigate(&mut self, target: &Target, url: &str) -> Result<()> {
    let reply = self.send(Some(target), "Page.navigate", json!({"url": url}))?;
    if let Some(text) = reply.get("errorText").and_then(Value::as_str) {
      return Err(Error::Refused {
        method: "Page.navigate".into(),
        message: text.into(),
      });
    }
    Ok(())
  }

  /// The page as a PNG.
  pub fn screenshot(&mut self, target: &Target) -> Result<Vec<u8>> {
    let reply = self.send(
      Some(target),
      "Page.captureScreenshot",
      json!({"format": "png"}),
    )?;
    let data = reply
      .get("data")
      .and_then(Value::as_str)
      .ok_or_else(|| Error::Ws("Page.captureScreenshot answers with no data".into()))?;
    Ok(BASE64.decode(data)?)
  }

  /// Evaluates an expression in the page, and gives what it came to, by
  /// value. What JSON has no hold for is its text, `NaN`; what is `undefined`
  /// is null. A throw is [`Error::Throw`].
  pub fn evaluate(&mut self, target: &Target, expression: &str) -> Result<Value> {
    let mut reply = self.send(
      Some(target),
      "Runtime.evaluate",
      json!({
        "expression": expression,
        "returnByValue": true,
        "awaitPromise": true,
      }),
    )?;
    if let Some(detail) = reply.get("exceptionDetails") {
      return Err(Error::Throw(throw_text(detail).into()));
    }
    let Some(result) = reply.get_mut("result").and_then(Value::as_object_mut) else {
      return Err(Error::Ws("Runtime.evaluate answers with no result".into()));
    };
    Ok(
      result
        .remove(&"value")
        .or_else(|| result.remove(&"unserializableValue"))
        .unwrap_or(Value::new_null()),
    )
  }

  /// A mouse event at a point of the page, in CSS pixels: `mouseMoved`,
  /// `mousePressed` or `mouseReleased`.
  pub fn mouse(
    &mut self,
    target: &Target,
    kind: &str,
    x: f64,
    y: f64,
    button: &str,
    click_count: u32,
  ) -> Result<()> {
    self
      .send(
        Some(target),
        "Input.dispatchMouseEvent",
        json!({
          "type": kind,
          "x": x,
          "y": y,
          "button": button,
          "clickCount": click_count,
        }),
      )
      .map(|_| ())
  }

  /// A click at a point of the page: the press and the release of the left button.
  pub fn click(&mut self, target: &Target, x: f64, y: f64) -> Result<()> {
    self.mouse(target, "mousePressed", x, y, "left", 1)?;
    self.mouse(target, "mouseReleased", x, y, "left", 1)
  }

  /// A key event: `keyDown`, `keyUp` or `char`, with the code of the key and
  /// its virtual key code.
  pub fn key(&mut self, target: &Target, kind: &str, key: &str, code: &str, vk: u32) -> Result<()> {
    self
      .send(
        Some(target),
        "Input.dispatchKeyEvent",
        json!({
          "type": kind,
          "key": key,
          "code": code,
          "windowsVirtualKeyCode": vk,
          "nativeVirtualKeyCode": vk,
        }),
      )
      .map(|_| ())
  }

  /// The viewport of the page: CSS pixels, and the scale of the device.
  pub fn viewport(&mut self, target: &Target, width: u32, height: u32, scale: f64) -> Result<()> {
    self
      .send(
        Some(target),
        "Emulation.setDeviceMetricsOverride",
        json!({
          "width": width,
          "height": height,
          "deviceScaleFactor": scale,
          "mobile": false,
        }),
      )
      .map(|_| ())
  }

  /// Text where the page has the focus, as a person types it: the input
  /// events of an editing element follow.
  pub fn insert_text(&mut self, target: &Target, text: &str) -> Result<()> {
    self
      .send(Some(target), "Input.insertText", json!({ "text": text }))
      .map(|_| ())
  }
}

/// What an evaluation threw: the exception when the page tells it, the word
/// of the debugger otherwise.
fn throw_text(detail: &Value) -> &str {
  detail
    .get("exception")
    .and_then(|exception| exception.get("description"))
    .or_else(|| detail.get("text"))
    .and_then(Value::as_str)
    .unwrap_or_default()
}
