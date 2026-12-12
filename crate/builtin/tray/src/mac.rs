//! The tray of macOS: an item of the system status bar, a menu under it, and
//! a small target object that turns the clicks of both into calls of the
//! channel of the tray.
//!
//! Every function here runs on the UI thread, in the closure of one
//! `run_on_ui` task: no V8 and no host call on this thread, and nothing
//! touches the state of the tray beyond one lock held for the moment of a
//! read or a write.
//!
//! Ownership: the registry of this module owns the status item and the target
//! of a live icon, and keeps the tray of JS through a weak reference. The
//! item owns its menu; the control of the button and the items of the menu
//! name the target weakly, so the reference of the registry is what answers
//! the clicks. The registry is of this thread alone: no AppKit object is
//! `Send`, and every task here runs on the main thread. The removal, on this
//! thread, is the one place that lets the references go.

use std::{
  cell::RefCell,
  ptr, slice,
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

/// One live icon: the native objects and the tray of JS they serve. The
/// registry owns the item and the target; the status bar and the control of
/// the button keep references of their own, which they let go when told.
struct UiTray {
  /// The tray of JS, where it still lives: the sweep takes a lost icon out.
  core: Weak<Core>,
  /// The item of the status bar, which owns its menu.
  item: Retained<NSStatusItem>,
  /// The target of the clicks of the button and of the items of the menu,
  /// which both name it weakly.
  target: Retained<TrayTarget>,
}

/// The icons of the process and the timer that sweeps them, on the UI thread
/// alone: the AppKit objects are no `Send`, and every task of the UI thread
/// and every firing of the timer runs on the main thread.
struct Registry {
  /// The live icons, one per tray.
  icon_li: Vec<UiTray>,
  /// The one sweep timer, while any icon is up.
  timer: Option<Retained<NSTimer>>,
}

thread_local! {
  /// The icons of the process, which the tasks of the UI thread reach.
  static REGISTRY: RefCell<Registry> = const { RefCell::new(Registry::new()) };
}

/// Runs `f` with the registry. The borrow is held for the call, and `f` never
/// reaches the registry again.
fn registry<R>(f: impl FnOnce(&mut Registry) -> R) -> R {
  REGISTRY.with(|registry| f(&mut registry.borrow_mut()))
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
  /// The target of the sweep timer: it holds nothing, and the timer holds it
  /// for as long as the timer runs.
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
      registry(|registry| registry.sweep());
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

impl Registry {
  /// A registry of no icons, with the sweep stopped.
  const fn new() -> Self {
    Self {
      icon_li: Vec::new(),
      timer: None,
    }
  }

  /// Keeps the icon of a tray, and starts the sweep where it is the first.
  /// The item and the target are the ones `icon_new` made, and the registry
  /// is their one owner.
  fn push(&mut self, core: &Arc<Core>, item: Retained<NSStatusItem>, target: Retained<TrayTarget>) {
    self.icon_li.push(UiTray {
      core: Arc::downgrade(core),
      item,
      target,
    });
    self.sweep_start();
  }

  /// Lets the icon at `at` go, and stops the sweep where it was the last.
  fn remove(&mut self, at: usize) {
    drop_icon(self.icon_li.remove(at));
    if self.icon_li.is_empty() {
      self.sweep_stop();
    }
  }

  /// Runs `f` with the native objects of the tray of `core`, where the icon
  /// lives: the item and the target. `f` runs under the borrow of the
  /// registry and never reaches it again.
  fn with_icon<R>(
    &self,
    core: &Arc<Core>,
    f: impl FnOnce(&NSStatusItem, &TrayTarget) -> R,
  ) -> Option<R> {
    let icon = self.icon_li.iter().find(|icon| {
      icon
        .core
        .upgrade()
        .is_some_and(|held| Arc::ptr_eq(&held, core))
    })?;
    Some(f(&icon.item, &icon.target))
  }

  /// Takes the icons of the trays no tray of JS holds any more out of the
  /// status bar, however they went.
  fn sweep(&mut self) {
    let mut at = 0;
    while at < self.icon_li.len() {
      if self.icon_li[at].core.upgrade().is_some() {
        at += 1;
      } else {
        self.remove(at);
      }
    }
  }

  /// Starts the sweep of the icons: one timer of the process runs while any
  /// icon is up, and the last removal stops it.
  fn sweep_start(&mut self) {
    if self.timer.is_some() {
      return;
    }
    let target = SweepTarget::new();
    // SAFETY: the target answers `sweep`, and the timer holds it for as long
    // as it lives. The main run loop fires the timer on the main thread.
    let timer = unsafe {
      NSTimer::scheduledTimerWithTimeInterval_target_selector_userInfo_repeats(
        SWEEP_AFTER_SECONDS,
        &target,
        sel!(sweep),
        None,
        true,
      )
    };
    self.timer = Some(timer);
  }

  /// Stops the sweep timer: no icon is up any more, and an idle client runs
  /// no timer of its own.
  fn sweep_stop(&mut self) {
    if let Some(timer) = self.timer.take() {
      timer.invalidate();
    }
  }
}

/// The tag the sender of an action carries: a menu item names its row, and
/// anything else, the button of the icon first of all, names none.
fn tag_of(sender: *mut AnyObject) -> NSInteger {
  unsafe { sender.as_ref() }
    .and_then(|sender| sender.downcast_ref::<NSMenuItem>())
    .map_or(BUTTON_TAG, |item| item.tag())
}

/// Takes one icon out of the status bar and drops the references of the
/// registry to it. The item leaves the status bar before its last reference
/// goes, and the menu, which the item owns, goes with it.
fn drop_icon(icon: UiTray) {
  // Only a live tray has rows to clear: the state of a tray that went with no
  // `rm` went with the tray of JS.
  if let Some(core) = icon.core.upgrade() {
    state_of(&core).menu.clear();
  }
  NSStatusBar::systemStatusBar().removeStatusItem(&icon.item);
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
  // The control of the button and the items of the menu name the target
  // weakly: the reference the registry takes is what keeps the clicks
  // answered.
  registry(|registry| registry.push(&core, item, target));
  Ok(())
}

/// Sets the image of an icon from RGBA bytes, one pixel 4 bytes, top row
/// first. The bytes of the page came in a box of their own; the bitmap of
/// the system makes the second copy, and keeps it.
pub(crate) fn icon_image_set(core: &Arc<Core>, rgba: Box<[u8]>, width: u32, height: u32) {
  let _ = registry(|registry| {
    registry.with_icon(core, |item, _target| {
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
    })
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
  let _ = registry(|registry| {
    registry.with_icon(core, move |item, target| {
      let Some(mtm) = MainThreadMarker::new() else {
        return;
      };
      let menu = NSMenu::initWithTitle(NSMenu::alloc(mtm), &NSString::from_str(MENU_TITLE));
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
      item.setMenu(Some(&menu));
      // The rows are the ones the tags of the items name: `fire` reads them
      // back on the click of an item.
      state_of(core).menu = row_li;
    })
  });
}

/// Removes the icon of a tray from the status bar at once, and drops the
/// references of the registry to its native objects. The tray of JS is gone
/// before this task posted, so nothing but the registry still holds it.
pub(crate) fn icon_rm(core: &Arc<Core>) {
  registry(|registry| {
    let Some(at) = registry.icon_li.iter().position(|icon| {
      icon
        .core
        .upgrade()
        .is_some_and(|held| Arc::ptr_eq(&held, core))
    }) else {
      // The sweep got there first.
      return;
    };
    registry.remove(at);
  });
}
