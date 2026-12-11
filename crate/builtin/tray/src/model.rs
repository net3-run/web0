//! The state one tray keeps, and the model of its menu.
//!
//! [`Core`] is shared between the thread of the context, which sets the
//! channel of the click callback, and the UI thread, which keeps the rest:
//! the addresses of the native objects and the rows of the menu. Everything
//! sits behind one lock, and neither thread holds it beyond the moment of a
//! read or a write.

use std::sync::{
  Arc, Mutex, MutexGuard, Weak,
  atomic::{AtomicU64, Ordering},
};

use web0_plugin::{FromJs, JsChannel, JsError};

/// The text of the error `create` answers where the platform has no tray.
pub const UNSUPPORTED_TEXT: &str = "tray unsupported on this platform";

/// The text of the error a call answers where the tray of the id is gone.
pub const TRAY_GONE_TEXT: &str = "the tray is gone";

/// The bytes one pixel of RGBA takes.
pub const PIXEL_BYTES: usize = 4;

/// The bytes one pixel line of a tray image carries, as the native
/// bitmap wants them: every sample of a pixel is one byte.
pub const BITS_PER_PIXEL: isize = (PIXEL_BYTES as isize) * 8;

/// Whether the platform of this build makes a tray icon. The platforms this
/// version does not carry answer `false`, and `create` refuses them.
#[must_use]
pub const fn supported() -> bool {
  cfg!(target_os = "macos")
}

/// The check `create` runs before it posts anything: `Err` with the text of
/// [`UNSUPPORTED_TEXT`] where the platform has no tray.
pub fn check_support(supported: bool) -> Result<(), JsError> {
  if supported {
    Ok(())
  } else {
    Err(JsError::error(UNSUPPORTED_TEXT))
  }
}

/// One item of the menu, as the page writes it. A field left out is the
/// default of its own: no mark, enabled, no line.
#[derive(FromJs, Debug, Default)]
pub struct MenuOpt {
  /// The id `onClick` answers with.
  pub id: Option<String>,
  /// The text of the item.
  pub title: Option<String>,
  /// The item shows a mark.
  pub checked: Option<bool>,
  /// The item answers clicks; `true` when left out.
  pub enabled: Option<bool>,
  /// The item is a line, and none of the other fields shows.
  pub separator: Option<bool>,
}

/// One row of the menu, as the UI thread keeps it: an item of the page with
/// its defaults filled in.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MenuRow {
  /// The id `onClick` answers with, empty on a separator.
  pub id: String,
  /// The text of the item, empty on a separator.
  pub title: String,
  /// The item shows a mark.
  pub checked: bool,
  /// The item answers clicks; a separator never does.
  pub enabled: bool,
  /// The item is a line.
  pub separator: bool,
}

/// Folds the items of the page into the rows of the menu. A separator keeps
/// none of its other fields: its id stays empty and it answers no click.
#[must_use]
pub fn rows_of(item_li: Vec<MenuOpt>) -> Vec<MenuRow> {
  item_li
    .into_iter()
    .map(|item| {
      let separator = item.separator.unwrap_or(false);
      let (id, title) = if separator {
        (String::new(), String::new())
      } else {
        (item.id.unwrap_or_default(), item.title.unwrap_or_default())
      };
      MenuRow {
        id,
        title,
        checked: item.checked.unwrap_or(false),
        enabled: !separator && item.enabled.unwrap_or(true),
        separator,
      }
    })
    .collect()
}

/// The id of the row `tag` names: empty past the menu, on the button of the
/// icon, and on a separator.
#[must_use]
pub fn menu_id(row_li: &[MenuRow], tag: isize) -> &str {
  usize::try_from(tag)
    .ok()
    .and_then(|at| row_li.get(at))
    .filter(|row| !row.separator)
    .map(|row| row.id.as_str())
    .unwrap_or("")
}

/// The RGBA bytes of one icon: the pixels want width * height * 4 bytes,
/// top row first.
pub fn pixels_of(rgba: &[u8], width: u32, height: u32) -> Result<Box<[u8]>, JsError> {
  let len = u64::from(width)
    .checked_mul(u64::from(height))
    .and_then(|len| len.checked_mul(PIXEL_BYTES as u64))
    .and_then(|len| usize::try_from(len).ok())
    .ok_or_else(|| JsError::range_error("iconSet: the pixels are too large"))?;
  if rgba.len() != len {
    return Err(JsError::range_error(format!(
      "iconSet: the pixels want {len} bytes, got {}",
      rgba.len()
    )));
  }
  Ok(rgba.into())
}

/// The state one tray keeps: the addresses of the native objects of the icon
/// and the rows of its menu, all written on the UI thread, and the channel
/// of the callback of `onClick`, set from the thread of the context.
#[derive(Default)]
pub struct Core {
  /// What the lock holds.
  pub state: Mutex<CoreState>,
}

/// What the lock of a tray holds.
#[derive(Default)]
pub struct CoreState {
  /// The address of the native status item while the icon lives, 0 when it
  /// does not.
  pub item: usize,
  /// The address of the native target of the clicks, with the icon.
  pub target: usize,
  /// The rows of the menu, as the tags of the items name them.
  pub menu: Vec<MenuRow>,
  /// The channel the UI thread emits the ids through. The last channel goes
  /// when a new one takes its place, and with the tray.
  pub channel: Option<JsChannel>,
}

impl Core {
  /// The state of a tray that makes no icon yet.
  #[must_use]
  pub fn new() -> Self {
    Self::default()
  }
}

/// The state of a tray. A panic of a holder poisons the lock, and the value
/// it wrote is still the one the other side reads.
pub fn state_of(core: &Core) -> MutexGuard<'_, CoreState> {
  core
    .state
    .lock()
    .unwrap_or_else(|poison| poison.into_inner())
}

/// The Arc the plugin hands around, spelled out once: `Send + Sync` is what
/// lets a tray cross into the closures of the UI thread.
pub type Shared = Arc<Core>;

/// The trays of the process, as the id of each names its tray of JS. An
/// entry whose tray went goes away when a lookup reads it.
static TRAY_LI: Mutex<Vec<(u64, Weak<Core>)>> = Mutex::new(Vec::new());

/// The id of the next tray, never 0 and never given twice.
static NEXT_TRAY: AtomicU64 = AtomicU64::new(1);

/// The table of the trays. A panic of a holder poisons the lock, and the
/// entries it wrote are still the ones the other side reads.
fn tray_li() -> MutexGuard<'static, Vec<(u64, Weak<Core>)>> {
  TRAY_LI.lock().unwrap_or_else(|poison| poison.into_inner())
}

/// Names a new tray, drops the entries of the trays that went, and keeps the
/// tray itself until its tray of JS goes away.
pub fn tray_new(core: &Arc<Core>) -> u64 {
  let id = NEXT_TRAY.fetch_add(1, Ordering::Relaxed);
  let mut tray_li = tray_li();
  tray_li.retain(|(_, weak)| weak.upgrade().is_some());
  tray_li.push((id, Arc::downgrade(core)));
  id
}

/// Forgets the tray `id`, on the `rm` of the page and on the drop of a tray
/// of JS that no `rm` took.
pub fn tray_rm(id: u64) {
  tray_li().retain(|(other, _)| *other != id);
}

/// The tray `id`, where it still lives.
pub fn core_of(id: u64) -> Result<Shared, JsError> {
  let mut tray_li = tray_li();
  let at = tray_li.iter().position(|(other, _)| *other == id);
  let Some(at) = at else {
    return Err(JsError::error(TRAY_GONE_TEXT));
  };
  match tray_li[at].1.upgrade() {
    Some(core) => Ok(core),
    // The tray of JS went: the entry goes with it, and the answer says so.
    None => {
      tray_li.remove(at);
      Err(JsError::error(TRAY_GONE_TEXT))
    }
  }
}
