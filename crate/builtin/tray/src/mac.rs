//! The tray of macOS: an item of the system status bar, a menu under it, and
//! a small target object that turns the clicks of both into calls of the
//! channel of the tray.
//!
//! Every function here runs on the UI thread, in the closure of one
//! `run_on_ui` task: no V8 and no host call on this thread, and nothing
//! touches the state of the tray beyond one lock held for the moment of a
//! read or a write.
//!
//! Ownership: the registry of this module keeps the native objects of a live
//! icon as the master references, and keeps the tray of JS through a weak
//! reference. The addresses go into the state of the tray, so the closures
//! of the later tasks find the objects by address. The AppKit types are
//! main-thread only, which the addresses carry: the references of Rust come
//! back at the removal, on this thread.

use std::{
  env::var_os,
  ptr, slice,
  sync::{Arc, Mutex, MutexGuard, OnceLock, Weak},
};

use objc2::{
  AnyThread, DefinedClass, MainThreadMarker, MainThreadOnly, define_class, msg_send,
  rc::Retained,
  runtime::{AnyObject, NSObject},
  sel,
};
use objc2_app_kit::{
  NSBitmapImageRep, NSControlStateValueOff, NSControlStateValueOn, NSImage, NSMenu, NSMenuItem,
  NSStatusBar, NSStatusItem, NSVariableStatusItemLength,
};
use objc2_foundation::{NSInteger, NSSize, NSString, NSTimer};

use crate::model::{BITS_PER_PIXEL, Core, MenuRow, PIXEL_BYTES, menu_id, state_of};

/// The seconds between two sweeps of an icon: the interval a page that lost
/// its tray without an `rm` waits.
const SWEEP_AFTER_SECONDS: f64 = 0.25;

/// Whether the tasks of the UI thread stand down, for the tests of the
/// crate: a test process makes no icon of its own, and the fake host of the
/// tests names the flag before the first call runs.
fn ui_off() -> bool {
  static UI_OFF: OnceLock<bool> = OnceLock::new();
  *UI_OFF.get_or_init(|| var_os("WEB0_TRAY_TEST_NO_UI").is_some())
}

/// The tag of the button of an icon: no row of the menu names it, so the
/// click of the button answers an empty id.
const BUTTON_TAG: NSInteger = -1;

/// The text of the menu itself, which no page sees.
const MENU_TITLE: &str = "tray";

/// The bits one sample of a pixel takes.
const BITS_PER_SAMPLE: NSInteger = 8;

/// The samples of one pixel: red, green, blue and alpha.
const SAMPLES_PER_PIXEL: NSInteger = 4;

/// One live icon: the addresses of the native objects, and the tray of JS it
/// serves, held weakly so the sweep sees a page that let the tray go. The
/// addresses are the master references: the removal is the one place that
/// lets them go.
struct UiTray {
  /// The tray of JS, where it still lives.
  core: Weak<Core>,
  /// The address of the Arc of the tray, for a removal by identity.
  key: usize,
  /// The address of the retained item of the status bar.
  item: usize,
  /// The address of the retained timer of the sweep.
  timer: usize,
}

/// The icons of the process, on the UI thread alone.
static ICON_LI: Mutex<Vec<UiTray>> = Mutex::new(Vec::new());

/// The icons of the process. A panic of a holder poisons the lock, and the
/// icons it wrote are still the ones the sweep reads.
fn icon_li() -> MutexGuard<'static, Vec<UiTray>> {
  ICON_LI.lock().unwrap_or_else(|poison| poison.into_inner())
}

// The class of the target of the clicks of one tray.
define_class! {
  /// The native target of the clicks of one tray: the sender of the action
  /// names a row of the menu, and the id of it goes through the channel.
  #[unsafe(super(NSObject))]
  #[name = "Web0TrayTarget"]
  #[ivars = Arc<Core>]
  struct TrayTarget;

  impl TrayTarget {
    /// The action of the button of the icon and of its menu items.
    #[unsafe(method(fire:))]
    fn fire(&self, sender: *mut AnyObject) {
      let core = self.ivars();
      let (id, channel) = {
        let state = state_of(core);
        (
          menu_id(&state.menu, tag_of(sender)).to_owned(),
          state.channel.clone(),
        )
      };
      if let Some(channel) = channel {
        // The emit posts to the thread of the context. A channel the page
        // closed on the way answers an error that goes nowhere.
        let _ = channel.emit((id,));
      }
    }

    /// The sweep of the timer of the icon.
    #[unsafe(method(sweep))]
    fn sweep(&self) {
      sweep_icons();
    }
  }
}

impl TrayTarget {
  /// The target of one tray, holding the tray itself.
  fn new(core: Arc<Core>) -> Retained<Self> {
    let this = Self::alloc().set_ivars(core);
    // SAFETY: the ivars are set before the object is shared, and `init` is
    // the designated initializer of the root class.
    unsafe { msg_send![super(this), init] }
  }
}

/// The tag the sender of an action carries: a menu item names its row, and
/// anything else, the button of the icon first of all, names none.
fn tag_of(sender: *mut AnyObject) -> NSInteger {
  unsafe { sender.as_ref() }
    .and_then(|sender| sender.downcast_ref::<NSMenuItem>())
    .map_or(BUTTON_TAG, |item| item.tag())
}

/// Runs `f` with the icon of `core`, where it lives. The registry holds the
/// native object, the state of the tray holds its address, and only the UI
/// thread calls this.
fn with_item<R>(core: &Core, f: impl FnOnce(&NSStatusItem) -> R) -> Option<R> {
  // SAFETY: the address names a status item the registry holds for as long
  // as the tray lives, and the UI thread reads it alone.
  let item = unsafe { (state_of(core).item as *const NSStatusItem).as_ref() }?;
  Some(f(item))
}

/// The target of the clicks of `core`, where it lives.
fn with_target(core: &Core) -> Option<&TrayTarget> {
  // SAFETY: the address names a target the registry holds for as long as the
  // tray lives, and the UI thread reads it alone.
  unsafe { (state_of(core).target as *const TrayTarget).as_ref() }
}

/// Lets the master references of one icon go: the timer stops first, for the
/// run loop of the main thread held one reference of it too, and the item
/// leaves the status bar before the last reference of it goes.
fn drop_icon(icon_li: &mut Vec<UiTray>, at: usize) {
  let icon = icon_li.remove(at);
  if icon.timer == 0 || icon.item == 0 {
    return;
  }
  // SAFETY: the two addresses are the references `icon_new` made, and the
  // removal is the one place that lets them go.
  let timer = unsafe { Retained::from_raw(icon.timer as *mut NSTimer) };
  if let Some(timer) = timer {
    timer.invalidate();
  }
  let item = unsafe { Retained::from_raw(icon.item as *mut NSStatusItem) };
  if let Some(item) = item {
    NSStatusBar::systemStatusBar().removeStatusItem(&item);
  }
}

/// The sweep of the icons: the trays no tray of JS holds any more leave the
/// status bar here, on the UI thread, however they went.
fn sweep_icons() {
  let mut icon_li = icon_li();
  let mut at = 0;
  while at < icon_li.len() {
    if icon_li[at].core.upgrade().is_some() {
      at += 1;
    } else {
      drop_icon(&mut icon_li, at);
    }
  }
}

/// Makes the icon of a tray: an item of the status bar that sizes itself
/// after its content, with the target of the clicks and the sweep of the
/// tray. `title` is the text the button shows next to the image.
pub(crate) fn icon_new(core: Arc<Core>, title: Option<String>) {
  if ui_off() {
    return;
  }
  let Some(mtm) = MainThreadMarker::new() else {
    // The host runs the tasks of the UI thread on the main thread; a host
    // that did not would make no icon here.
    return;
  };
  let item = NSStatusBar::systemStatusBar().statusItemWithLength(NSVariableStatusItemLength);
  let target = TrayTarget::new(Arc::clone(&core));
  if let Some(button) = item.button(mtm) {
    // SAFETY: the target is the one this task made, and `fire:` answers an
    // action of it.
    unsafe {
      button.setTag(BUTTON_TAG);
      button.setTarget(Some(&target));
      button.setAction(Some(sel!(fire:)));
    }
    if let Some(title) = &title {
      button.setTitle(&NSString::from_str(title));
    }
  }
  // The sweep of this one icon: the last removal takes the last timer with
  // it, so an idle client runs none.
  //
  // SAFETY: the target answers `sweep`, and the timer is the one the
  // registry keeps.
  let timer = unsafe {
    NSTimer::scheduledTimerWithTimeInterval_target_selector_userInfo_repeats(
      SWEEP_AFTER_SECONDS,
      &target,
      sel!(sweep),
      None,
      true,
    )
  };
  {
    let mut state = state_of(&core);
    state.item = Retained::as_ptr(&item) as usize;
    state.target = Retained::as_ptr(&target) as usize;
  }
  icon_li().push(UiTray {
    core: Arc::downgrade(&core),
    key: Arc::as_ptr(&core) as usize,
    item: Retained::as_ptr(&item) as usize,
    timer: Retained::as_ptr(&timer) as usize,
  });
}

/// Sets the image of an icon from RGBA bytes, one pixel 4 bytes, top row
/// first. The bytes came over the ABI of 0305 without a copy, and this task
/// makes the one copy the bitmap of the system keeps.
pub(crate) fn icon_image_set(core: &Arc<Core>, rgba: Box<[u8]>, width: u32, height: u32) {
  if ui_off() {
    return;
  }
  let _ = with_item(core, |item| {
    let Some(mtm) = MainThreadMarker::new() else {
      return;
    };
    let Some(button) = item.button(mtm) else {
      return;
    };
    let Some(rep) = bitmap_of(&rgba, width, height) else {
      return;
    };
    let image = NSImage::new();
    image.setSize(NSSize::new(f64::from(width), f64::from(height)));
    image.addRepresentation(&rep);
    button.setImage(Some(&image));
  });
}

/// The bitmap of the system that carries `rgba`: it allocates bytes of its
/// own, and the pixels of the page go into them once.
fn bitmap_of(rgba: &[u8], width: u32, height: u32) -> Option<Retained<NSBitmapImageRep>> {
  use objc2_app_kit::NSCalibratedRGBColorSpace;
  let width_i = NSInteger::try_from(width).ok()?;
  let height_i = NSInteger::try_from(height).ok()?;
  // SAFETY: the arguments carry the shape of the pixels of the page, the
  // extern static is the constant of AppKit, and the bitmap keeps bytes of
  // its own, which the copy below fills.
  let rep = unsafe {
    NSBitmapImageRep::initWithBitmapDataPlanes_pixelsWide_pixelsHigh_bitsPerSample_samplesPerPixel_hasAlpha_isPlanar_colorSpaceName_bytesPerRow_bitsPerPixel(
      NSBitmapImageRep::alloc(),
      ptr::null_mut(),
      width_i,
      height_i,
      BITS_PER_SAMPLE,
      SAMPLES_PER_PIXEL,
      true,
      false,
      NSCalibratedRGBColorSpace,
      width_i * (PIXEL_BYTES as NSInteger),
      BITS_PER_PIXEL,
    )
  }?;
  let dst = rep.bitmapData();
  if dst.is_null() {
    return None;
  }
  // The task checked the length of the bytes against width * height * 4
  // before it posted.
  //
  // SAFETY: the bitmap carries width * height * 4 bytes, as the task
  // checked before it posted.
  unsafe {
    slice::from_raw_parts_mut(dst, rgba.len()).copy_from_slice(rgba);
  }
  Some(rep)
}

/// Hangs the menu of a tray under its icon: one item of the menu per row of
/// the tray, a separator as a line, and every item aimed at the target of
/// the tray. An empty list hangs an empty menu, which the click of the
/// button cannot open.
pub(crate) fn icon_menu_set(core: &Arc<Core>, row_li: Vec<MenuRow>) {
  if ui_off() {
    return;
  }
  let target = with_target(core);
  let _ = with_item(core, |item| {
    let Some(mtm) = MainThreadMarker::new() else {
      return;
    };
    let menu = NSMenu::initWithTitle(NSMenu::alloc(mtm), &NSString::from_str(MENU_TITLE));
    if let Some(target) = target {
      for (at, row) in row_li.iter().enumerate() {
        if row.separator {
          let line = NSMenuItem::separatorItem(mtm);
          menu.addItem(&line);
          continue;
        }
        // SAFETY: the target is the one of the tray, and `fire:` answers an
        // action of it.
        let entry = unsafe {
          let entry = NSMenuItem::initWithTitle_action_keyEquivalent(
            NSMenuItem::alloc(mtm),
            &NSString::from_str(&row.title),
            None,
            &NSString::from_str(""),
          );
          entry.setTag(NSInteger::try_from(at).unwrap_or(BUTTON_TAG));
          entry.setTarget(Some(target));
          entry.setAction(Some(sel!(fire:)));
          entry
        };
        entry.setState(if row.checked {
          NSControlStateValueOn
        } else {
          NSControlStateValueOff
        });
        entry.setEnabled(row.enabled);
        menu.addItem(&entry);
      }
    }
    item.setMenu(Some(&menu));
    // The rows are the ones the tags of the items name: `fire` reads them
    // back on the click of an item.
    state_of(core).menu = row_li;
  });
}

/// Removes the icon of a tray from the status bar at once, and forgets the
/// addresses of the native objects. The tray of JS is gone before this task
/// posted, so nothing but the registry still holds it.
pub(crate) fn icon_rm(core: &Arc<Core>) {
  if ui_off() {
    return;
  }
  let key = Arc::as_ptr(core) as usize;
  let mut icon_li = icon_li();
  let Some(at) = icon_li.iter().position(|icon| icon.key == key) else {
    // The sweep got there first.
    return;
  };
  drop_icon(&mut icon_li, at);
  let mut state = state_of(core);
  state.item = 0;
  state.target = 0;
  state.menu.clear();
}
