//! The tray of the platforms this version does not carry: `create` refuses
//! them before it posts anything, so the tasks here never run.

use std::sync::Arc;

use web0_plugin::JsError;

use crate::model::{Core, MenuRow};

/// No icon: the gate of `create` refuses the platform first.
pub(crate) fn icon_new(_core: Arc<Core>, _id: u64, _title: Option<String>) -> Result<(), JsError> {
  Ok(())
}

/// No icon to set an image on.
pub(crate) fn icon_image_set(_id: u64, _rgba: Box<[u8]>, _width: u32, _height: u32) {}

/// No icon to hang a menu on.
pub(crate) fn icon_menu_set(_id: u64, _core: &Arc<Core>, _row_li: Vec<MenuRow>) {}

/// Nothing to remove.
pub(crate) fn icon_rm_by_id(_id: u64) {}

/// No thread to post to.
pub(crate) fn icon_rm_post(_id: u64) {}
