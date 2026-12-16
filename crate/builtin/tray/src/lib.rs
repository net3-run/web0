//! The tray plugin of web0 (`web0:tray`): a status icon of the desktop with
//! a menu, as an optional external plugin the application enables with
//! `loadPlugin(['tray'])`.
//!
//! The page imports the module, keeps the handle of one tray, and passes its
//! id to the calls that go to the desktop:
//!
//! ```js
//! import { create, iconSet, menuSet, onClick, rm } from 'web0:tray'
//! const tray = await create()
//! await iconSet(tray.id(), rgba, 16, 16)
//! await menuSet(tray.id(), [{ id: 'quit', title: 'Quit' }])
//! onClick(tray.id(), id => console.log(id))
//! await rm(tray)
//! ```
//!
//! Every call that touches the desktop runs one round of the UI thread of
//! the host, where there is no V8 and no host call, and answers a Promise
//! that settles when the round came back. The click of the icon and the
//! click of a menu item travel the other way, through the channel of the
//! tray, and answer the id of the menu row, an empty string for the button.
//!
//! The icon goes away when the page calls `rm`, when the page loses the
//! wrapper, or when the context closes: the removal of the wrapper posts the
//! id of the tray to the main queue of the host, which takes a lost icon out
//! of the status bar. An icon keeps the application alive while no window is
//! left (2003), until `rm` or the wrapper goes. macOS carries the tray of this
//! version; the other platforms get the error of `create`.

pub mod model;

#[cfg(target_os = "macos")]
mod mac;
#[cfg(target_os = "macos")]
use mac as platform;
#[cfg(not(target_os = "macos"))]
mod stub;
use core::ffi::{CStr, c_char};

#[cfg(not(target_os = "macos"))]
use stub as platform;
use web0_plugin::{plugin, raw::FnDesc};

/// The plugin a page imports as `web0:tray`.
#[plugin(name = "tray", const_li = [api::OPT_TITLE])]
pub mod api {
  use std::sync::{Arc, atomic::Ordering};

  use web0_plugin::{Env, JsError, JsFunction, KeepAliveGuard, Own, PinnedBuf, Take, export};

  use crate::{
    model::{
      Core, MenuOpt, check_support, core_of, pixel_bytes_of, row_li_of, state_of, supported,
      tray_new, tray_rm,
    },
    platform,
  };

  /// The key of an optional pair of `create([[OPT_TITLE, "text"]])`: the
  /// text the button of the icon shows next to the image.
  pub const OPT_TITLE: u32 = 0;

  /// A tray icon of the desktop, as the opaque handle the page keeps. The
  /// calls that go to the UI thread take the id of the tray, and the icon
  /// goes away when the page calls `rm`, when the wrapper is collected, or
  /// when the context closes.
  #[web0_plugin::resource]
  pub struct Tray {
    /// The state the UI thread and the thread of the page share.
    pub(crate) core: Arc<Core>,
    /// The id of the tray, as the calls of the desktop name it.
    pub(crate) id: u64,
    /// The demand that keeps the app up while the icon is there (2003). The
    /// `rm` gives it back once the icon is out; the drop gives it back with the
    /// wrapper, and the close of the context drops what is left.
    keep_alive: Option<KeepAliveGuard>,
  }

  impl Drop for Tray {
    /// Drops the entry of the tray from the table of the plugin, whatever
    /// took the wrapper: an `rm`, the collector, or the close of the
    /// context. The first of the `rm` and the drop takes the icon out: it
    /// posts the id to the main queue, which owns the native objects and
    /// needs neither V8 nor the context of the page.
    fn drop(&mut self) {
      tray_rm(self.id);
      if !self.core.removed.swap(true, Ordering::AcqRel) {
        platform::icon_rm_post(self.id);
      }
    }
  }

  /// The methods of the tray, on the wrapper of the resource.
  #[export]
  impl Tray {
    /// The id of the tray, as the calls of the desktop name it. The page
    /// passes it to `iconSet`, `menuSet` and `onClick`.
    #[export]
    pub fn id(&self) -> u64 {
      self.id
    }
  }

  /// Folds the optional pairs of the page into the text of the button. The
  /// keys are the constants of the module, and the order does not matter.
  fn title_of(pair_li: Vec<(u32, String)>) -> Option<String> {
    pair_li.into_iter().fold(
      None,
      |title, (key, text)| {
        if key == OPT_TITLE { Some(text) } else { title }
      },
    )
  }

  /// Makes a tray icon, with an optional list of pairs of key and value for
  /// the parts the page writes: the keys are the constants of the module,
  /// and an unknown key goes unnoticed. The platform has to carry a tray,
  /// and the call runs one round of the UI thread. The icon is what keeps the
  /// app alive while no window is left (2003).
  #[export]
  pub async fn create(opt_li: Option<Vec<(u32, String)>>) -> Result<Own<Tray>, JsError> {
    let title = title_of(opt_li.unwrap_or_default());
    check_support(supported())?;
    let core = Arc::new(Core::new());
    let id = tray_new(&core);
    let posted = Env::run_on_ui({
      let core = Arc::clone(&core);
      move || platform::icon_new(core, id, title)
    })
    .await;
    let err = match posted {
      Ok(Ok(())) => {
        // The icon is there: the demand goes in before the wrapper exists, and
        // an icon that cannot keep the app up goes out again.
        let keep_alive = match KeepAliveGuard::add() {
          Ok(keep_alive) => keep_alive,
          Err(err) => {
            tray_rm(id);
            platform::icon_rm_post(id);
            return Err(err.into());
          }
        };
        return Ok(Own::new(Tray {
          core,
          id,
          keep_alive: Some(keep_alive),
        }));
      }
      Ok(Err(err)) | Err(err) => err,
    };
    tray_rm(id);
    Err(err)
  }

  /// Removes a tray icon and drops it. The call runs one round of the UI
  /// thread, and the icon is out of the status bar when it answers: the demand
  /// that kept the app up goes with it (2003).
  #[export]
  pub async fn rm(mut tray: Take<Tray>) -> Result<(), JsError> {
    let id = tray.id;
    let first = !tray.core.removed.swap(true, Ordering::AcqRel);
    // The demand outlives the icon by the round below: a wrapper dropped inside
    // it would give the demand back while the status bar still shows the icon.
    let keep_alive = tray.keep_alive.take();
    drop(tray);
    if !first {
      return Ok(());
    }
    Env::run_on_ui(move || platform::icon_rm_by_id(id)).await?;
    drop(keep_alive);
    Ok(())
  }

  /// Sets the image of a tray from RGBA bytes, one pixel 4 bytes, top row
  /// first, at the width and the height the call names. The bytes of the page
  /// go into a box on the thread of the page, and that box goes into the
  /// bitmap of the system on the UI thread: two copies between the page and
  /// the status bar, and the bitmap keeps its own.
  #[export(js_name = "iconSet")]
  pub async fn icon_set(id: u64, rgba: PinnedBuf, width: u32, height: u32) -> Result<(), JsError> {
    core_of(id)?;
    let bytes = pixel_bytes_of(&rgba, width, height)?;
    Env::run_on_ui(move || platform::icon_image_set(id, bytes, width, height)).await
  }

  /// Sets the menu of a tray: one item per entry, a `separator` entry as a
  /// line, and none of the other fields of a separator shows. An item
  /// without a title shows no text, one without `enabled` is enabled, and
  /// one without `checked` carries no mark. The click of the button and of
  /// an item answer the id of the row through the callback of `onClick`.
  #[export(js_name = "menuSet")]
  pub async fn menu_set(id: u64, item_li: Vec<MenuOpt>) -> Result<(), JsError> {
    let core = core_of(id)?;
    let row_li = row_li_of(item_li);
    Env::run_on_ui(move || platform::icon_menu_set(id, &core, row_li)).await
  }

  /// Hangs the callback the clicks of a tray answer through: the click of
  /// the button answers an empty string, and the click of a menu item
  /// answers the id of its row. A call with a callback takes the one of
  /// before away, and a call with `None` leaves none.
  ///
  /// The function rides in the channel of the tray alone: the plugin keeps
  /// no value of JS in state of its own, so the heap of the page holds no
  /// cycle through it, and the channel goes with the tray.
  #[export(js_name = "onClick")]
  pub fn on_click(env: &Env<'_>, id: u64, cb: Option<JsFunction<'_>>) -> Result<(), JsError> {
    let core = core_of(id)?;
    let channel = match &cb {
      Some(fn_word) => Some(env.channel(fn_word)?),
      None => None,
    };
    state_of(&core).channel = channel;
    Ok(())
  }
}

/// The descriptor of the function `name` of the plugin, as the page imports
/// it. No part of the page module: the fake host of a test drives the
/// entries of the ABI through it. `None` for a name the plugin does not
/// export, which the tests of the crate alone read.
#[doc(hidden)]
#[must_use]
pub fn desc_of(name: &str) -> Option<&'static FnDesc> {
  __WEB0_FN_LI
    .iter()
    .copied()
    .find(|desc| desc_name(desc.name) == name.as_bytes())
}

/// The bytes of a C name of the registration, without the end.
fn desc_name(name: *const c_char) -> &'static [u8] {
  // SAFETY: the registration carries names of this module, each a C string
  // that lives for the process.
  unsafe { CStr::from_ptr(name) }.to_bytes()
}
