//! The plugin against the host of the tests: the registration reaches the
//! table of the host, and one call of `add` answers through the slow entry
//! of its descriptor, the way the host of the client drives a plugin. The
//! reference is `crate/builtin/tray`.

use std::{mem::size_of, ptr, sync::OnceLock};

use web0_plugin::raw;
use web0_plugin___NAME__::desc_of;
use web0_plugin_test_host::{
  env, install,
  value::{none_slot, u32_slot},
};

/// Registers the plugin with the host of the tests, once.
fn register() {
  static REGISTERED: OnceLock<()> = OnceLock::new();
  REGISTERED.get_or_init(|| {
    let host = install();
    let mut plugin = raw::Plugin {
      abi_version: raw::ABI_VERSION,
      struct_size: size_of::<raw::Plugin>() as u32,
      plugin_name: ptr::null(),
      register_fn: None,
      context_created: None,
      context_destroyed: None,
    };
    // SAFETY: the host table is the one of the tests, and the table is local.
    assert_eq!(
      unsafe { web0_plugin___NAME__::web0_plugin_main(host, &mut plugin) },
      raw::OK
    );
    let register_fn = plugin.register_fn.expect("the registration");
    // SAFETY: the registration only hands the descriptors over.
    assert_eq!(unsafe { register_fn(host) }, raw::OK);
  });
}

#[test]
fn add_answers_through_the_host() {
  register();
  let desc = desc_of("add").expect("the descriptor of add");
  let arg_li = [u32_slot(2), u32_slot(3)];
  let mut ret = none_slot();
  let entry = desc.entry.expect("the slow entry");
  // SAFETY: the slots live for the call, and the entry only reads them.
  let status = unsafe { entry(env(), arg_li.as_ptr(), 2, &mut ret) };
  assert_eq!(status, raw::OK);
  assert_eq!(ret.tag, raw::TAG_U32);
  // SAFETY: the tag of the answer says the word of the slot is a `u32`.
  assert_eq!(unsafe { ret.u.u32 }, 5);
}
