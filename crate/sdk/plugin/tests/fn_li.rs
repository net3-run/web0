//! The registration by list: functions written in a module of their own, named
//! by `#[plugin(fn_li = [...])]`, and the constants the metadata carries.

use core::{ffi::CStr, mem::size_of, ptr};

use web0_plugin::raw::{self, Slot, SlotU};
use web0_plugin_test_host::{env, install, state::lock_state};

mod math {
  /// Adds two numbers.
  #[web0_plugin::export]
  pub fn add(a: u32, b: u32) -> u32 {
    a + b
  }

  /// Takes one from another.
  #[web0_plugin::export]
  pub fn sub(a: u32, b: u32) -> u32 {
    a.wrapping_sub(b)
  }

  /// A constant the page may see.
  pub const MODE: u32 = 3;

  /// A counter the page may hold: a resource of the plugin.
  #[web0_plugin::resource]
  pub struct Counter;
}

#[web0_plugin::plugin(name = "math", fn_li = [math::add, math::sub], obj_li = [math::Counter], const_li = [math::MODE])]
mod api {}

#[test]
fn the_list_registers_the_functions_it_names() {
  let host = install();
  let mut plugin = raw::Plugin {
    abi_version: raw::ABI_VERSION,
    struct_size: size_of::<raw::Plugin>() as u32,
    plugin_name: ptr::null(),
    register_fn: None,
    context_created: None,
    context_destroyed: None,
  };
  // SAFETY: the table is the one of the test, and the table is local.
  assert_eq!(unsafe { web0_plugin_main(host, &mut plugin) }, raw::OK);
  let name = unsafe { CStr::from_ptr(plugin.plugin_name) };
  assert_eq!(name.to_str().expect("UTF-8"), "math");
  // SAFETY: the registration only hands the descriptors over.
  assert_eq!(
    unsafe { plugin.register_fn.expect("register")(host) },
    raw::OK
  );
  let state = lock_state();
  assert_eq!(state.registered, ["add", "sub"]);
  let type_li: Vec<&str> = state
    .obj_li
    .iter()
    .map(|entry| entry.name.as_str())
    .collect();
  assert_eq!(type_li, ["Counter"]);
  drop(state);

  // The descriptor of a function of the list is the one `#[export]` made.
  let desc = &math::__WEB0_FN_ADD;
  let arg_li = [
    Slot {
      tag: raw::TAG_U32,
      u: SlotU { u32: 2 },
    },
    Slot {
      tag: raw::TAG_U32,
      u: SlotU { u32: 40 },
    },
  ];
  let mut ret = Slot {
    tag: raw::TAG_NONE,
    u: SlotU { u64: 0 },
  };
  // SAFETY: the entry only reads the slots of the call.
  let status = unsafe { desc.entry.expect("the entry")(env(), arg_li.as_ptr(), 2, &mut ret) };
  assert_eq!(status, raw::OK);
  assert_eq!((ret.tag, unsafe { ret.u.u32 }), (raw::TAG_U32, 42));
}
