//! The state one tray keeps, and the model of its menu.
//!
//! [`Core`] is shared between the thread of the context, which sets the
//! channel of the click callback, and the UI thread, which keeps the rows of
//! the menu. The native objects live in the registry of the platform, which
//! owns them. Everything sits behind one lock, and neither thread holds it
//! beyond the moment of a read or a write.

use std::{
  collections::VecDeque,
  sync::{
    Arc, OnceLock, Weak,
    atomic::{AtomicBool, AtomicU64, Ordering},
  },
};

use ihash::{HashMap, HashMapExt};
use parking_lot::{Mutex, MutexGuard};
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
pub fn row_li_of(item_li: Vec<MenuOpt>) -> Vec<MenuRow> {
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
pub fn pixel_bytes_of(rgba: &[u8], width: u32, height: u32) -> Result<Box<[u8]>, JsError> {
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

/// The state one tray keeps: the rows of its menu, written on the UI thread,
/// and the channel of the callback of `onClick`, set from the thread of the
/// context. The native objects of the icon live in the registry of the
/// platform, which owns them.
#[derive(Default)]
pub struct Core {
  /// What the lock holds.
  pub state: Mutex<CoreState>,
  /// Set once the icon of the tray is on its way out: the `rm` of the page
  /// and the drop of the wrapper both name it, and only one takes the icon
  /// out of the status bar.
  pub removed: AtomicBool,
}

/// What the lock of a tray holds.
#[derive(Default)]
pub struct CoreState {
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

/// The state of a tray, behind one lock of the process.
pub fn state_of(core: &Core) -> MutexGuard<'_, CoreState> {
  core.state.lock()
}

/// The Arc the plugin hands around, spelled out once: `Send + Sync` is what
/// lets a tray cross into the closures of the UI thread.
pub type Shared = Arc<Core>;

/// The trays of the process, by the id each one names.
struct Table {
  /// The tray each id names, while its tray of JS lives.
  tray_li: HashMap<u64, Weak<Core>>,
  /// The ids a creation checks for a tray that went, oldest first. A check
  /// either drops the entry or sends its id back to the end of the line, so
  /// the table stays as long as the trays alive and the few that just went.
  sweep_li: VecDeque<u64>,
}

impl Table {
  fn new() -> Self {
    Self {
      tray_li: HashMap::new(),
      sweep_li: VecDeque::new(),
    }
  }

  /// Checks the oldest id of the line: an entry whose tray went leaves the
  /// table, and one still alive takes its turn again.
  fn sweep(&mut self) {
    let Some(id) = self.sweep_li.pop_front() else {
      return;
    };
    match self.tray_li.get(&id) {
      Some(weak) if weak.strong_count() == 0 => {
        self.tray_li.remove(&id);
      }
      Some(_) => self.sweep_li.push_back(id),
      None => {}
    }
  }
}

static TRAY_LI: OnceLock<Mutex<Table>> = OnceLock::new();

/// The id of the next tray, never 0 and never given twice.
static NEXT_TRAY: AtomicU64 = AtomicU64::new(1);

/// The table of the trays, behind one lock of the process.
fn tray_li() -> MutexGuard<'static, Table> {
  TRAY_LI.get_or_init(|| Mutex::new(Table::new())).lock()
}

/// Names a new tray and keeps it until its tray of JS goes away. The same
/// call checks one entry whose tray went, so no dead entry stays forever.
pub fn tray_new(core: &Arc<Core>) -> u64 {
  let id = NEXT_TRAY.fetch_add(1, Ordering::Relaxed);
  let mut table = tray_li();
  table.tray_li.insert(id, Arc::downgrade(core));
  table.sweep_li.push_back(id);
  table.sweep();
  id
}

/// Forgets the tray `id`, on the `rm` of the page and on the drop of a tray
/// of JS that no `rm` took. Its id leaves the sweep line when the line reads
/// it again.
pub fn tray_rm(id: u64) {
  tray_li().tray_li.remove(&id);
}

/// The tray `id`, where it still lives.
pub fn core_of(id: u64) -> Result<Shared, JsError> {
  let mut table = tray_li();
  match table.tray_li.get(&id).and_then(Weak::upgrade) {
    Some(core) => Ok(core),
    // The tray of JS went: the entry goes with it, and the answer says so.
    None => {
      table.tray_li.remove(&id);
      Err(JsError::error(TRAY_GONE_TEXT))
    }
  }
}

#[cfg(test)]
mod test {
  use super::*;

  #[test]
  fn the_table_keeps_no_tray_that_went() {
    // A tray that no `rm` took leaves its weak entry behind: the checks that
    // follow take it away, one per creation, so the table stays small however
    // many trays came and went.
    for _ in 0..64 {
      let core = Arc::new(Core::new());
      tray_new(&core);
    }
    for _ in 0..64 {
      let core = Arc::new(Core::new());
      tray_rm(tray_new(&core));
    }
    let len = tray_li().tray_li.len();
    assert!(len <= 2, "{len} entries of trays that went");

    let core = Arc::new(Core::new());
    let id = tray_new(&core);
    drop(core);
    let error = core_of(id).err().expect("the tray went");
    assert_eq!(error.message(), TRAY_GONE_TEXT);
    assert!(!tray_li().tray_li.contains_key(&id));
  }
}
