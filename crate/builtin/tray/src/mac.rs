//! The tray of macOS: an item of the system status bar, a menu under it, and
//! a small target object that turns the clicks of both into calls of the
//! channel of the tray.
//!
//! Every function here runs on the UI thread, in the closure of one
//! `run_on_ui` task: no V8 and no host call on this thread, and nothing
//! touches the state of the tray beyond one lock held for the moment of a
//! read or a write.
//!
//! Ownership: the registry of this module keeps the native object of a live
//! icon as the master reference, and keeps the tray of JS through a weak
//! reference. The address goes into the state of the tray, so the closures
//! of the later tasks find the object by address. The AppKit types are
//! main-thread only, which the address carries: the reference of Rust comes
//! back at the removal, on this thread.

use std::{
  mem, ptr, slice,
  sync::{Arc, Weak},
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
use parking_lot::{Mutex, MutexGuard};
use web0_plugin::JsError;

use crate::model::{BITS_PER_PIXEL, Core, MenuRow, PIXEL_BYTES, menu_id, state_of};

/// The seconds between two sweeps of the icons: the interval a page that lost
/// its tray without an `rm` waits.
const SWEEP_AFTER_SECONDS: f64 = 0.25;

/// The tag of the button of an icon: no row of the menu names it, so the
/// click of the button answers an empty id.
const BUTTON_TAG: NSInteger = -1;

/// The text of the menu itself, which no page sees.
const MENU_TITLE: &str = "tray";

/// The bits one sample of a pixel takes.
const BITS_PER_SAMPLE: NSInteger = 8;

/// The samples of one pixel: red, green, blue and alpha.
const SAMPLES_PER_PIXEL: NSInteger = 4;

/// One live icon: the address of the native object, and the tray of JS it
/// serves, held weakly so the sweep sees a page that let the tray go. The
/// address is the master reference: the removal is the one place that lets it
/// go.
struct UiTray {
  /// The tray of JS, where it still lives.
  core: Weak<Core>,
  /// The address of the retained item of the status bar.
  item: usize,
}

/// The icons of the process, on the UI thread alone.
static ICON_LI: Mutex<Vec<UiTray>> = Mutex::new(Vec::new());

/// The icons of the process, behind the one lock of the registry.
fn icon_li() -> MutexGuard<'static, Vec<UiTray>> {
  ICON_LI.lock()
}

// The class of the target of the clicks of one tray.
define_class! {
  /// The native target of the clicks of one tray: the sender of the action
  /// names a row of the menu, and the id of it goes through the channel.
  #[unsafe(super(NSObject))]
  #[name = "Web0TrayTarget"]
  #[ivars = Weak<Core>]
  struct TrayTarget;

  impl TrayTarget {
    /// The action of the button of the icon and of its menu items.
    #[unsafe(method(fire:))]
    fn fire(&self, sender: *mut AnyObject) {
      // The tray of JS went without an `rm`: the sweep takes the icon away,
      // and the click has nowhere to go.
      let Some(core) = self.ivars().upgrade() else {
        return;
      };
      let (id, channel) = {
        let state = state_of(&core);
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
  }
}

impl TrayTarget {
  /// The target of one tray, holding the tray weakly: the click never keeps
  /// the tray of JS alive, and the sweep is what takes a lost icon out.
  fn new(core: &Arc<Core>) -> Retained<Self> {
    let this = Self::alloc().set_ivars(Arc::downgrade(core));
    // SAFETY: the ivars are set before the object is shared, and `init` is
    // the designated initializer of the root class.
    unsafe { msg_send![super(this), init] }
  }
}

// The class of the one sweep timer of the process.
define_class! {
  /// The target of the sweep timer: it holds nothing, and the timer's run
  /// loop holds it for as long as the timer runs.
  #[unsafe(super(NSObject))]
  #[name = "Web0TraySweep"]
  #[ivars = ()]
  struct SweepTarget;

  impl SweepTarget {
    /// The sweep of the icons, once per interval.
    #[unsafe(method(sweep))]
    fn sweep(&self) {
      // An NSTimer fires on the run loop it was scheduled on, which is the
      // main run loop: the AppKit calls of the sweep are at home here.
      debug_assert!(MainThreadMarker::new().is_some());
      sweep_icons();
    }
  }
}

impl SweepTarget {
  /// The target of the sweep timer, which holds nothing.
  fn new() -> Retained<Self> {
    let this = Self::alloc().set_ivars(());
    // SAFETY: there are no ivars to set, and `init` is the designated
    // initializer of the root class.
    unsafe { msg_send![super(this), init] }
  }
}

/// The address of the one sweep timer, 0 while no icon is up.
static SWEEP_TIMER: Mutex<usize> = Mutex::new(0);

/// The sweep timer of the process.
fn sweep_timer() -> MutexGuard<'static, usize> {
  SWEEP_TIMER.lock()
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

/// Lets the master reference of one icon go, and clears the addresses the
/// state of its tray names. The item leaves the status bar before its last
/// reference goes.
fn drop_icon(icon_li: &mut Vec<UiTray>, at: usize) {
  let icon = icon_li.remove(at);
  // The state of the tray names the native objects: it goes with them, and
  // nothing reads an address the registry let go.
  if let Some(core) = icon.core.upgrade() {
    let mut state = state_of(&core);
    state.item = 0;
    state.target = 0;
    state.menu.clear();
  }
  if icon.item == 0 {
    return;
  }
  // SAFETY: the address is the reference `icon_new` made, and the removal is
  // the one place that lets it go.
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
  let empty = icon_li.is_empty();
  drop(icon_li);
  if empty {
    sweep_stop();
  }
}

/// Starts the sweep of the icons: one timer of the process runs while any
/// icon is up, and the last removal stops it.
fn sweep_start() {
  let mut timer = sweep_timer();
  if *timer != 0 {
    return;
  }
  let target = SweepTarget::new();
  // SAFETY: the target answers `sweep`, and the run loop of the main thread
  // keeps the timer until it is invalidated.
  let scheduled = unsafe {
    NSTimer::scheduledTimerWithTimeInterval_target_selector_userInfo_repeats(
      SWEEP_AFTER_SECONDS,
      &target,
      sel!(sweep),
      None,
      true,
    )
  };
  *timer = Retained::as_ptr(&scheduled) as usize;
}

/// Stops the sweep timer: no icon is up any more, and an idle client runs no
/// timer of its own.
fn sweep_stop() {
  let mut timer = sweep_timer();
  let address = mem::take(&mut *timer);
  if address == 0 {
    return;
  }
  // SAFETY: the address is the reference `sweep_start` made, and the run
  // loop of the main thread held one too, which `invalidate` lets go.
  let scheduled = unsafe { Retained::from_raw(address as *mut NSTimer) };
  if let Some(scheduled) = scheduled {
    scheduled.invalidate();
  }
}

/// Makes the icon of a tray: an item of the status bar that sizes itself
/// after its content, with the target of the clicks. `title` is the text the
/// button shows next to the image. An error where the status bar makes no
/// button; off the main thread the host broke its promise, the log says so,
/// and no AppKit object comes up.
pub(crate) fn icon_new(core: Arc<Core>, title: Option<String>) -> Result<(), JsError> {
  let Some(mtm) = MainThreadMarker::new() else {
    // The host runs the tasks of the UI thread on the main thread. Where it
    // did not, no AppKit object may come up: the log names the broken
    // promise, and the tray is one the host cannot show.
    log::error!("web0: the UI thread of the host is not the main thread");
    return Ok(());
  };
  let item = NSStatusBar::systemStatusBar().statusItemWithLength(NSVariableStatusItemLength);
  let target = TrayTarget::new(&core);
  let Some(button) = item.button(mtm) else {
    NSStatusBar::systemStatusBar().removeStatusItem(&item);
    return Err(JsError::error("the status bar made no button for the tray"));
  };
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
  {
    let mut state = state_of(&core);
    state.item = Retained::as_ptr(&item) as usize;
    state.target = Retained::as_ptr(&target) as usize;
  }
  let mut icon_li = icon_li();
  let first = icon_li.is_empty();
  icon_li.push(UiTray {
    core: Arc::downgrade(&core),
    item: Retained::as_ptr(&item) as usize,
  });
  drop(icon_li);
  if first {
    sweep_start();
  }
  Ok(())
}

/// Sets the image of an icon from RGBA bytes, one pixel 4 bytes, top row
/// first. The bytes of the page came in a box of their own; the bitmap of
/// the system makes the second copy, and keeps it.
pub(crate) fn icon_image_set(core: &Arc<Core>, rgba: Box<[u8]>, width: u32, height: u32) {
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
/// addresses of its native objects. The tray of JS is gone before this task
/// posted, so nothing but the registry still holds it.
pub(crate) fn icon_rm(core: &Arc<Core>) {
  let mut icon_li = icon_li();
  let Some(at) = icon_li.iter().position(|icon| {
    icon
      .core
      .upgrade()
      .is_some_and(|held| Arc::ptr_eq(&held, core))
  }) else {
    // The sweep got there first.
    return;
  };
  drop_icon(&mut icon_li, at);
  let empty = icon_li.is_empty();
  drop(icon_li);
  if empty {
    sweep_stop();
  }
}
