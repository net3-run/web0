//! The plugin of the tray against the host of the tests: the entries of the
//! ABI drive the registration, the tray of a `create`, the round of the UI
//! thread of every call that touches the desktop, the `rm` of a tray and the
//! tray that goes without one, the callback of the clicks, and the model the
//! items of a menu cross through.

use std::{
  ffi::{CStr, c_void},
  mem::{size_of, take},
  ptr,
  sync::{MutexGuard, OnceLock},
};

use web0_plugin::{
  ToJs,
  entry::run,
  raw::{self, Slot, SlotU},
};
use web0_plugin_test_host::{
  buffer::{buf_word, buffer_of, close_context, keep_alive_any, keep_alive_count, reopen_context},
  env,
  future::wake_waker,
  handle::finalize_res,
  install, state,
  state::{FakeFuture, Promise, Settled, Thrown, Value, lock_state},
  value::{key_of, none_slot, push, res_slot, u32_slot, u64_slot, value_of, value_slot},
  window::{pending_token, run_ui_tasks, take_ops},
};
use web0_plugin_tray::{
  api::__web0_method_li,
  desc_of,
  model::{
    MenuOpt, MenuRow, PIXEL_BYTES, TRAY_GONE_TEXT, UNSUPPORTED_TEXT, check_support, menu_id,
    pixel_bytes_of, row_li_of,
  },
};

/// The descriptor of the function `name` of the plugin, which the tests know.
fn fn_of(name: &str) -> &'static raw::FnDesc {
  desc_of(name).expect("a function of the plugin")
}

/// A test of the file runs alone, on the state of the host it starts from:
/// the promises, the calls, the channels and what the host took are the ones
/// of this test, not the residue of the one before.
fn serial() -> MutexGuard<'static, ()> {
  let guard = state::serial();
  let mut state = lock_state();
  state.op_li.clear();
  state.ui_li.clear();
  state.wake_li.clear();
  state.future_li.clear();
  state.call_li.clear();
  state.sub_li.clear();
  state.channel_li.clear();
  state.channel_call_li.clear();
  // The keep-alive of the one context starts from none: a tray of a test of
  // before is no reason for this one to stay up.
  state.keep_alive = 0;
  state.keep_alive_any = false;
  // The asks of the caller start from none, as `reset_window` does: a test of
  // before that called `Env::caller` must not count into this one.
  state.caller_gets = 0;
  drop(state);
  guard
}

/// Registers the plugin with the host of the tests, once: the resource of the
/// tray needs its type in the table of the host, and the tests the names of
/// its functions.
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
      unsafe { web0_plugin_tray::web0_plugin_main(host, &mut plugin) },
      raw::OK
    );
    let register_fn = plugin.register_fn.expect("the registration");
    // SAFETY: the registration only hands the descriptors over.
    assert_eq!(unsafe { register_fn(host) }, raw::OK);
  });
}

/// Runs the entry of `desc` with `arg_li` and answers its status and slot.
fn call(desc: &raw::FnDesc, arg_li: &[Slot]) -> (raw::Status, Slot) {
  install();
  register();
  lock_state().thrown = None;
  let mut ret = none_slot();
  let entry = desc.entry.expect("the slow entry");
  // SAFETY: the slots live for the call, and the entry only reads them.
  let status = unsafe {
    entry(
      env(),
      arg_li.as_ptr(),
      u32::try_from(arg_li.len()).unwrap_or(u32::MAX),
      &mut ret,
    )
  };
  (status, ret)
}

/// What the last call of the thread threw.
fn thrown() -> Option<Thrown> {
  lock_state().thrown.clone()
}

/// The names of the functions the host registered.
fn registered() -> Vec<String> {
  lock_state().registered.clone()
}

/// How many wrappers of resources the host holds.
fn res_count() -> usize {
  lock_state().res_li.len()
}

/// How many channels of the context the host holds.
fn channel_count() -> usize {
  lock_state().channel_li.len()
}

/// Whether the channel `at` of the context is closed.
fn channel_closed_at(at: usize) -> bool {
  lock_state()
    .channel_li
    .get(at)
    .is_some_and(|channel| channel.closed)
}

/// The entry of the method `name` of the resource of the plugin.
fn method_entry(name: &str) -> raw::Entry {
  install();
  register();
  for (_, desc) in &__web0_method_li() {
    let text = unsafe { CStr::from_ptr(desc.name) };
    if text.to_bytes() == name.as_bytes() {
      return desc.entry.expect("the entry of the method");
    }
  }
  panic!("the method {name} is not one of the plugin");
}

/// Calls the method `entry` on `arg_li`, as the host does: the borrows of the
/// call go back when it ends.
fn call_method(entry: raw::Entry, arg_li: &[Slot]) -> (raw::Status, Slot) {
  let mark = lock_state().borrow_li.len();
  lock_state().thrown = None;
  let mut ret = none_slot();
  // SAFETY: the slots live for the call, and the entry only reads them.
  let status = unsafe {
    entry(
      env(),
      arg_li.as_ptr(),
      u32::try_from(arg_li.len()).unwrap_or(u32::MAX),
      &mut ret,
    )
  };
  let mut state = lock_state();
  while state.borrow_li.len() > mark {
    let (at, exclusive) = state.borrow_li.pop().expect("a borrow");
    let held = &mut state.res_li[at];
    if exclusive {
      held.exclusive = false;
    } else {
      held.shared -= 1;
    }
  }
  (status, ret)
}

/// An object of the page out of pairs of key and value.
fn obj_of(pair_li: impl IntoIterator<Item = (&'static str, Value)>) -> Value {
  Value::Obj(
    pair_li
      .into_iter()
      .map(|(key, value)| (key_of(key), value))
      .collect(),
  )
}

/// An array of the page, as the values make it.
fn arr_of(item_li: Vec<Option<Value>>) -> Slot {
  value_slot(push(Value::Arr(item_li)))
}

/// A function of the page, for the arguments of `TAG_FN`.
fn fn_slot() -> Slot {
  Slot {
    tag: raw::TAG_FN,
    u: SlotU {
      val: push(Value::Fn(0)),
    },
  }
}

/// The slot of a buffer of the host, as the value the page names: the pin of
/// `PinnedBuf` takes a value, not a copy of its bytes.
fn buf_slot(bytes: &[u8]) -> Slot {
  value_slot(buf_word(buffer_of(bytes)))
}

/// The record of one promise of an async entry of the plugin (0306).
#[derive(Clone, Copy)]
struct PromiseAt {
  at: usize,
}

/// Runs an async entry as the host does: it makes the promise, records the
/// future, and polls it at once.
fn call_future(desc: &raw::FnDesc, arg_li: &[Slot]) -> PromiseAt {
  let (status, ret) = call(desc, arg_li);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(ret.tag, raw::TAG_FUTURE, "the entry answers a future");
  let head = unsafe { ret.u.fut };
  assert!(!head.is_null(), "the entry names a future");
  let future = unsafe { *head };
  let at = {
    let mut state = lock_state();
    state.next_future_id += 1;
    let id = state.next_future_id;
    let at = state.future_li.len();
    state.future_li.push(Some(FakeFuture {
      id,
      poll: future.poll,
      drop: future.drop,
      data: future.data as usize,
      promise: Promise::Pending,
      finished: false,
    }));
    at
  };
  poll_future_at(at);
  PromiseAt { at }
}

/// One poll of the future `at`, then the settle of its promise where the poll
/// is done: the drop of the head runs once.
fn poll_future_at(at: usize) {
  let (id, poll, data) = {
    let state = lock_state();
    let Some(Some(entry)) = state
      .future_li
      .get(at)
      .filter(|entry| entry.as_ref().is_some_and(|entry| !entry.finished))
    else {
      return;
    };
    (entry.id, entry.poll, entry.data)
  };
  let poll = poll.expect("the poll of the future");
  let mut ret = none_slot();
  // SAFETY: the head and the data live until the drop below.
  let status = unsafe {
    poll(
      env(),
      data as *mut c_void,
      raw::Waker {
        ctx: id,
        wake: Some(wake_waker),
      },
      &mut ret,
    )
  };
  {
    let mut state = lock_state();
    let thrown = state.thrown.clone();
    let Some(Some(entry)) = state.future_li.get_mut(at) else {
      return;
    };
    if entry.finished {
      return;
    }
    match status {
      raw::OK => {
        // A value of the table travels as its word, which `Settled::of` does
        // not copy.
        let bits = match ret.tag {
          raw::TAG_VALUE => (unsafe { ret.u.val }) as u64,
          _ => Settled::of(&ret).bits,
        };
        entry.promise = Promise::Resolved(Settled { tag: ret.tag, bits });
      }
      raw::THROW => {
        entry.promise = Promise::Rejected(thrown.expect("the future throws"));
      }
      raw::PENDING => match thrown {
        Some(thrown) => entry.promise = Promise::Rejected(thrown),
        None => return,
      },
      other => panic!("the poll answers {other}"),
    }
  }
  finish_future(at);
}

/// The head of the future `at` goes, as the host does once the promise
/// settled.
fn finish_future(at: usize) {
  let (data, drop) = {
    let mut state = lock_state();
    let Some(Some(entry)) = state.future_li.get_mut(at) else {
      return;
    };
    if entry.finished {
      return;
    }
    entry.finished = true;
    (entry.data, entry.drop)
  };
  if let Some(drop_fn) = drop {
    unsafe { drop_fn(data as *mut c_void) };
  }
}

/// The waker ids the host fired since the last drain, and one poll of the
/// future of each id, as the host of a real context does.
fn drain_wakes() -> usize {
  let id_li = take(&mut lock_state().wake_li);
  let mut polled = 0;
  for id in id_li {
    let at = lock_state()
      .future_li
      .iter()
      .position(|entry| entry.as_ref().is_some_and(|entry| entry.id == id));
    if let Some(at) = at {
      poll_future_at(at);
      polled += 1;
    }
  }
  polled
}

/// The promise of the future `at`.
fn promise_of(at: usize) -> Promise {
  lock_state()
    .future_li
    .get(at)
    .and_then(|entry| entry.as_ref())
    .map(|entry| entry.promise.clone())
    .expect("the future of the test")
}

/// The value a promise settled with, or a failure of the test.
fn resolved_of(at: usize) -> Settled {
  match promise_of(at) {
    Promise::Resolved(settled) => settled,
    Promise::Pending => panic!("the promise is pending"),
    Promise::Rejected(thrown) => panic!("the promise was rejected: {}", thrown.message),
  }
}

/// What a promise was rejected with, or a failure of the test.
fn rejected_of(at: usize) -> Thrown {
  match promise_of(at) {
    Promise::Rejected(thrown) => thrown,
    _ => panic!("the call is not refused"),
  }
}

/// The flags of one row of a menu, as the probe packs them.
const CHECKED: u32 = 1;
const ENABLED: u32 = 2;
const SEPARATOR: u32 = 4;

/// The rows a call of the tests answers, as the tuple of the fields of one
/// row: id, title, and the flags of checked, enabled and separator.
type RowTuple = (String, String, u32);

/// Reads the first argument of a call of the tests as a menu, through the
/// real conversion of the ABI.
fn probe(item_li: Slot) -> Result<Vec<RowTuple>, Option<Thrown>> {
  install();
  let arg_li = [item_li];
  let mut ret = none_slot();
  let status = unsafe {
    run(env(), arg_li.as_ptr(), 1, &mut ret, "probe", |env, arg| {
      let row_li: Vec<RowTuple> = row_li_of(arg.get::<Vec<MenuOpt>>(0, "probe")?)
        .into_iter()
        .map(|row| {
          let flags = u32::from(row.checked) * CHECKED
            + u32::from(row.enabled) * ENABLED
            + u32::from(row.separator) * SEPARATOR;
          (row.id, row.title, flags)
        })
        .collect();
      // SAFETY: the env is the one of the call.
      ToJs::to_slot(&row_li, env)
    })
  };
  if status != raw::OK {
    return Err(thrown());
  }
  // The rows the probe answered are the ones the test reads back, through
  // the value table of the host.
  let word = unsafe { ret.u.val };
  let Some(Value::Arr(rows)) = value_of(word) else {
    panic!("the probe answers the rows");
  };
  Ok(rows.into_iter().flatten().map(row_of).collect())
}

/// The tuple of one row, as the array of the host spells it.
fn row_of(row: Value) -> RowTuple {
  let Value::Arr(field_li) = row else {
    return (String::new(), String::new(), 0);
  };
  let text = |at: usize| match field_li.get(at) {
    Some(Some(Value::Str(text))) => text.clone(),
    _ => String::new(),
  };
  let flags = |at: usize| match field_li.get(at) {
    Some(Some(Value::U32(flags))) => *flags,
    _ => 0,
  };
  (text(0), text(1), flags(2))
}

// The model, through the conversion of the ABI.

#[test]
fn items_of_a_menu_cross_as_rows() {
  let _test = serial();
  let item_li = arr_of(vec![
    Some(obj_of([
      ("id", Value::Str("quit".to_owned())),
      ("title", Value::Str("Quit".to_owned())),
      ("checked", Value::Bool(true)),
      ("enabled", Value::Bool(false)),
    ])),
    Some(obj_of([("id", Value::Str("about".to_owned()))])),
  ]);
  let rows = probe(item_li).expect("the items cross");
  assert_eq!(
    rows,
    vec![
      ("quit".to_owned(), "Quit".to_owned(), CHECKED),
      ("about".to_owned(), String::new(), ENABLED),
    ]
  );
}

#[test]
fn an_item_left_empty_takes_the_defaults() {
  let _test = serial();
  let item_li = arr_of(vec![Some(obj_of([]))]);
  let rows = probe(item_li).expect("the item crosses");
  assert_eq!(rows, vec![(String::new(), String::new(), ENABLED)]);
}

#[test]
fn a_separator_keeps_none_of_its_other_fields() {
  let _test = serial();
  let item_li = arr_of(vec![Some(obj_of([
    ("separator", Value::Bool(true)),
    ("id", Value::Str("x".to_owned())),
    ("title", Value::Str("X".to_owned())),
    ("enabled", Value::Bool(false)),
  ]))]);
  let rows = probe(item_li).expect("the separator crosses");
  assert_eq!(rows, vec![(String::new(), String::new(), SEPARATOR)]);
}

#[test]
fn the_items_of_a_menu_want_an_array() {
  let _test = serial();
  let not_an_array = u32_slot(5);
  let error = probe(not_an_array).expect_err("a number is no array of items");
  let thrown = error.expect("the host threw");
  assert_eq!(thrown.kind, raw::ERR_KIND_TYPE);
  assert!(thrown.message.contains("number"), "{}", thrown.message);
}

#[test]
fn rows_of_the_model_match_the_conversion() {
  let row_li = row_li_of(vec![
    MenuOpt {
      id: Some("quit".to_owned()),
      ..MenuOpt::default()
    },
    MenuOpt {
      separator: Some(true),
      enabled: Some(false),
      ..MenuOpt::default()
    },
  ]);
  assert_eq!(
    row_li,
    vec![
      MenuRow {
        id: "quit".to_owned(),
        title: String::new(),
        checked: false,
        enabled: true,
        separator: false,
      },
      MenuRow {
        id: String::new(),
        title: String::new(),
        checked: false,
        enabled: false,
        separator: true,
      },
    ]
  );
}

#[test]
fn the_id_of_a_click_names_its_row() {
  let row_li = row_li_of(vec![
    MenuOpt {
      id: Some("one".to_owned()),
      ..MenuOpt::default()
    },
    MenuOpt {
      separator: Some(true),
      ..MenuOpt::default()
    },
    MenuOpt {
      id: Some("three".to_owned()),
      ..MenuOpt::default()
    },
  ]);
  assert_eq!(menu_id(&row_li, 0), "one");
  assert_eq!(menu_id(&row_li, 1), "", "a separator answers no id");
  assert_eq!(menu_id(&row_li, 2), "three");
  assert_eq!(menu_id(&row_li, 3), "", "past the menu");
  assert_eq!(menu_id(&row_li, -1), "", "the button of the icon");
  assert_eq!(menu_id(&row_li, isize::MAX), "", "far past the menu");
}

#[test]
fn the_pixels_want_their_shape() {
  let rgba = vec![7u8; 16 * 16 * PIXEL_BYTES];
  let bytes = pixel_bytes_of(&rgba, 16, 16).expect("the pixels fit the icon");
  assert_eq!(bytes.len(), rgba.len());

  let short = vec![7u8; 3];
  let error = pixel_bytes_of(&short, 1, 1).expect_err("three bytes are no pixel");
  let message = error.to_string();
  assert!(message.contains("want 4 bytes, got 3"), "{message}");

  let empty: Vec<u8> = Vec::new();
  pixel_bytes_of(&empty, 0, 0).expect("an icon of no pixels is one");
  let error = pixel_bytes_of(&empty, 1, 1).expect_err("one pixel wants its bytes");
  assert!(error.to_string().contains("want 4 bytes, got 0"));

  let error = pixel_bytes_of(&rgba, u32::MAX, u32::MAX).expect_err("the shape overflows");
  assert!(error.to_string().contains("too large"));
}

#[test]
fn a_platform_without_a_tray_is_refused() {
  let error = check_support(false).expect_err("no tray on the platform");
  assert_eq!(error.to_string(), UNSUPPORTED_TEXT);
  check_support(true).expect("a platform with a tray takes the icon");
}

// The plugin, through the entries of the ABI.

/// The tray of one `create`: the id the page names it by, and the word of
/// the wrapper the host holds.
struct TrayOf {
  id: u64,
  wrapper: raw::Value,
}

/// Makes one tray, through the entry of the ABI and one round of the UI
/// thread whose closures the test skips.
fn tray_create() -> TrayOf {
  let at = call_future(fn_of("create"), &[]);
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1, "the create wakes once the round is back");
  assert_eq!(take_ops(), vec!["ui_post".to_owned()]);
  let settled = resolved_of(at.at);
  assert_eq!(
    settled.tag,
    raw::TAG_VALUE,
    "the create answers the wrapper"
  );
  TrayOf {
    id: id_of(settled.bits as raw::Value),
    wrapper: settled.bits as raw::Value,
  }
}

/// The first tray of a test: with no tray before it, the icon is the one
/// reason the app stays up with no window left (2003).
fn tray_of() -> TrayOf {
  let tray = tray_create();
  assert_eq!(keep_alive_count(), 1, "one icon, one demand");
  assert!(keep_alive_any(), "the app is held");
  tray
}

/// The id of a tray, as the method of the wrapper answers it.
fn id_of(wrapper: raw::Value) -> u64 {
  let arg_li = [res_slot(wrapper)];
  let entry = method_entry("id");
  let (status, ret) = call_method(entry, &arg_li);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  match ret.tag {
    raw::TAG_U64 => unsafe { ret.u.u64 },
    raw::TAG_U32 => u64::from(unsafe { ret.u.u32 }),
    raw::TAG_F64 => (unsafe { ret.u.f64 }) as u64,
    tag => panic!("the id of a tray is a number, got tag {tag}"),
  }
}

/// Runs `iconSet` of one tray of one pixel, and answers the promise.
fn icon_set(id: u64, bytes: &[u8]) -> PromiseAt {
  let rgba = buf_slot(bytes);
  let arg_li = [u64_slot(id), rgba, u32_slot(1), u32_slot(1)];
  call_future(fn_of("iconSet"), &arg_li)
}

/// The pair of key and value of the options of a `create`.
fn pair_of(key: u32, text: &str) -> Value {
  Value::Arr(vec![
    Some(Value::U32(key)),
    Some(Value::Str(text.to_owned())),
  ])
}

#[test]
fn the_plugin_registers_its_functions() {
  let _test = serial();
  install();
  register();
  let names = registered();
  for name in ["create", "rm", "iconSet", "menuSet", "onClick"] {
    assert!(names.iter().any(|other| other == name), "{name} is in");
  }
  assert_eq!(names.len(), 5, "no function of the page is left out");
}

#[test]
fn create_makes_a_tray_on_one_round_of_the_ui_thread() {
  let _test = serial();
  let before = res_count();
  let at = call_future(fn_of("create"), &[]);
  // The first poll posts the task of the UI thread and waits.
  assert_eq!(take_ops(), vec!["ui_post".to_owned()]);
  pending_token();
  assert!(matches!(promise_of(at.at), Promise::Pending));
  // The round comes back: the create answers the wrapper of the tray.
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1);
  let settled = resolved_of(at.at);
  assert_eq!(settled.tag, raw::TAG_VALUE);
  assert_ne!(settled.bits, 0, "the wrapper is a value");
  assert_eq!(res_count(), before + 1, "the host holds one tray");
  // The whole path, the post and the take alike, named the caller from the
  // env itself: the plugin never asked the host for it.
  assert_eq!(lock_state().caller_gets, 0);
}

#[test]
fn create_without_options_makes_a_tray_too() {
  let _test = serial();
  let arg_li: [Slot; 0] = [];
  let at = call_future(fn_of("create"), &arg_li);
  run_ui_tasks();
  drain_wakes();
  assert!(
    matches!(promise_of(at.at), Promise::Resolved(_)),
    "the list of the pairs is optional"
  );
}

#[test]
fn create_with_pairs_makes_a_tray_too() {
  let _test = serial();
  let opt_li = arr_of(vec![Some(pair_of(0, "web0")), Some(pair_of(9, "unknown"))]);
  let at = call_future(fn_of("create"), &[opt_li]);
  run_ui_tasks();
  drain_wakes();
  assert!(
    matches!(promise_of(at.at), Promise::Resolved(_)),
    "the pairs of an unknown key go unnoticed"
  );
}

#[test]
fn rm_removes_the_tray_and_its_entry() {
  let _test = serial();
  let tray = tray_of();
  let id = tray.id;
  let at = call_future(fn_of("rm"), &[res_slot(tray.wrapper)]);
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1);
  let settled = resolved_of(at.at);
  assert_eq!(
    (settled.tag, settled.bits),
    (raw::TAG_NONE, 0),
    "the rm answers nothing"
  );
  assert_eq!(take_ops(), vec!["ui_post".to_owned()]);
  // The icon is out and the demand went with it: the app may quit.
  assert_eq!(keep_alive_count(), 0, "the rm gives the demand back");
  assert!(!keep_alive_any(), "no demand holds the app after the rm");
  // The tray of the id is gone, and the icon of it follows on the UI
  // thread.
  let after = icon_set(id, &[1, 2, 3, 4]);
  let thrown = rejected_of(after.at);
  assert!(
    thrown.message.contains(TRAY_GONE_TEXT),
    "{}",
    thrown.message
  );
  assert!(take_ops().is_empty(), "no round of the UI thread ran");
}

#[test]
fn two_trays_of_one_context_hold_two_demands() {
  let _test = serial();
  let first = tray_create();
  assert_eq!(keep_alive_count(), 1, "the first icon is one demand");
  let second = tray_create();
  assert_eq!(keep_alive_count(), 2, "the second icon adds one");
  assert!(keep_alive_any());

  let at = call_future(fn_of("rm"), &[res_slot(first.wrapper)]);
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1);
  resolved_of(at.at);
  assert_eq!(keep_alive_count(), 1, "one icon is still there");
  assert!(keep_alive_any(), "one demand holds the app");

  let at = call_future(fn_of("rm"), &[res_slot(second.wrapper)]);
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1);
  resolved_of(at.at);
  assert_eq!(keep_alive_count(), 0, "the last icon gives its demand back");
  assert!(!keep_alive_any());
}

#[test]
fn rm_twice_names_the_wrapper_closed() {
  let _test = serial();
  let tray = tray_of();
  let at = call_future(fn_of("rm"), &[res_slot(tray.wrapper)]);
  run_ui_tasks();
  drain_wakes();
  resolved_of(at.at);
  let (status, _) = call(fn_of("rm"), &[res_slot(tray.wrapper)]);
  assert_eq!(status, raw::THROW);
  let thrown = thrown().expect("the second rm throws");
  assert!(
    thrown.message.contains("the resource is closed"),
    "{}",
    thrown.message
  );
}

#[test]
fn a_tray_the_page_lost_goes_without_an_rm() {
  let _test = serial();
  let tray = tray_of();
  let id = tray.id;
  // V8 collected the wrapper: the host calls the drop of the type, and the
  // drop of the tray takes its entry out of the table of the plugin.
  finalize_res(res_count() - 1);
  assert_eq!(keep_alive_count(), 0, "the drop gives the demand back");
  assert!(!keep_alive_any());
  let after = icon_set(id, &[1, 2, 3, 4]);
  let thrown = rejected_of(after.at);
  assert!(
    thrown.message.contains(TRAY_GONE_TEXT),
    "{}",
    thrown.message
  );
}

#[test]
fn the_close_of_a_context_gives_the_tray_demand_back() {
  let _test = serial();
  tray_of();
  // The context goes first: the host drops the demands that are left, and the
  // drop of the tray after it changes nothing.
  close_context();
  assert_eq!(keep_alive_count(), 0, "the close gives the demand back");
  assert!(!keep_alive_any());
  finalize_res(res_count() - 1);
  assert_eq!(
    keep_alive_count(),
    0,
    "a drop after the close changes nothing"
  );
  reopen_context();
}

#[test]
fn icon_set_wants_the_bytes_of_its_shape() {
  let _test = serial();
  let tray = tray_of();
  let short = icon_set(tray.id, &[1, 2, 3]);
  let thrown = rejected_of(short.at);
  assert!(
    thrown.message.contains("want 4 bytes, got 3"),
    "{}",
    thrown.message
  );
  assert!(take_ops().is_empty(), "no round of the UI thread ran");

  let one_pixel = icon_set(tray.id, &[1, 2, 3, 4]);
  assert_eq!(take_ops(), vec!["ui_post".to_owned()]);
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1);
  let settled = resolved_of(one_pixel.at);
  assert_eq!((settled.tag, settled.bits), (raw::TAG_NONE, 0));
}

#[test]
fn menu_set_posts_the_rows_of_the_items() {
  let _test = serial();
  let tray = tray_of();
  let item_li = arr_of(vec![
    Some(obj_of([
      ("id", Value::Str("quit".to_owned())),
      ("title", Value::Str("Quit".to_owned())),
    ])),
    Some(obj_of([("separator", Value::Bool(true))])),
    Some(obj_of([("id", Value::Str("about".to_owned()))])),
  ]);
  let at = call_future(fn_of("menuSet"), &[u64_slot(tray.id), item_li]);
  assert_eq!(take_ops(), vec!["ui_post".to_owned()]);
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1);
  let settled = resolved_of(at.at);
  assert_eq!((settled.tag, settled.bits), (raw::TAG_NONE, 0));
}

#[test]
fn menu_set_wants_an_array_of_items() {
  let _test = serial();
  let tray = tray_of();
  let not_an_array = u32_slot(5);
  // The items cross before the call runs: a list that is no array is the
  // exception of the entry, not of the promise.
  let (status, _) = call(fn_of("menuSet"), &[u64_slot(tray.id), not_an_array]);
  assert_eq!(status, raw::THROW);
  let thrown = thrown().expect("a number is no array of items");
  assert_eq!(thrown.kind, raw::ERR_KIND_TYPE);
  assert!(thrown.message.contains("number"), "{}", thrown.message);
  assert!(take_ops().is_empty(), "no round of the UI thread ran");
}

#[test]
fn on_click_mounts_the_callback_of_the_tray() {
  let _test = serial();
  let tray = tray_of();
  let (status, _) = call(fn_of("onClick"), &[u64_slot(tray.id), fn_slot()]);
  assert_eq!(status, raw::OK, "{:?}", thrown());
  assert_eq!(channel_count(), 1, "the callback rides in a channel");

  // A call with a callback takes the one of before away: the host lets the
  // function of the old channel go.
  let (status, _) = call(fn_of("onClick"), &[u64_slot(tray.id), fn_slot()]);
  assert_eq!(status, raw::OK);
  assert_eq!(channel_count(), 2);
  assert!(
    channel_closed_at(0),
    "the channel of the callback of before closed"
  );
  assert!(!channel_closed_at(1));

  // A call with nothing leaves none: the channel of before goes with it.
  let (status, _) = call(fn_of("onClick"), &[u64_slot(tray.id), none_slot()]);
  assert_eq!(status, raw::OK);
  assert!(channel_closed_at(1), "the last channel closed");

  // The callback wants a function of the page.
  let (status, _) = call(fn_of("onClick"), &[u64_slot(tray.id), u32_slot(5)]);
  assert_eq!(status, raw::THROW);
  let thrown = thrown().expect("a number is no callback");
  assert!(thrown.message.contains("function"), "{}", thrown.message);
}

#[test]
fn on_click_of_an_unknown_tray_is_refused() {
  let _test = serial();
  let (status, _) = call(fn_of("onClick"), &[u64_slot(4242), fn_slot()]);
  assert_eq!(status, raw::THROW);
  let thrown = thrown().expect("no tray of the id");
  assert!(
    thrown.message.contains(TRAY_GONE_TEXT),
    "{}",
    thrown.message
  );
}
