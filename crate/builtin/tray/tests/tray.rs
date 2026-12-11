//! The plugin of the tray against the host of the tests: the entries of the
//! ABI drive the registration, the tray of a `create`, the round of the UI
//! thread of every call that touches the desktop, the `rm` of a tray and the
//! tray that goes without one, the callback of the clicks, and the model the
//! items of a menu cross through.

use web0_plugin::{ToJs, entry::run};
mod host;

use host::{
  Promise, PromiseAt, ValueOf, arr_of, buf_slot, call, call_future, drain_wakes, fn_slot, obj_of,
  pending_token, promise_of, res_slot, run_ui_tasks, take_ops, u32_slot, u64_slot,
};
use web0_plugin::raw::{self, Slot};
use web0_plugin_tray::{
  desc_of,
  model::{
    MenuOpt, MenuRow, PIXEL_BYTES, TRAY_GONE_TEXT, UNSUPPORTED_TEXT, check_support, menu_id,
    pixels_of, rows_of,
  },
};

/// The flags of one row of a menu, as the probe packs them.
const CHECKED: u32 = 1;
const ENABLED: u32 = 2;
const SEPARATOR: u32 = 4;

/// The rows a call of the tests answers, as the tuple of the fields of one
/// row: id, title, and the flags of checked, enabled and separator.
type RowTuple = (String, String, u32);

/// Reads the first argument of a call of the tests as a menu, through the
/// real conversion of the ABI: the entries the macro makes use the same
/// `ArgLi::get` this probe runs, and the answer crosses back as the rows.
fn probe(item_li: Slot) -> Result<Vec<RowTuple>, Option<host::Thrown>> {
  host::install_test();
  let arg_li = [item_li];
  let mut ret = host::none_slot();
  let status = unsafe {
    run(
      host::env_of_test(),
      arg_li.as_ptr(),
      1,
      &mut ret,
      "probe",
      |env, arg| {
        let row_li: Vec<RowTuple> = rows_of(arg.get::<Vec<MenuOpt>>(0, "probe")?)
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
      },
    )
  };
  if status != raw::OK {
    return Err(host::thrown());
  }
  // The rows the probe answered are the ones the test reads back, through
  // the value table of the host.
  let word = unsafe { ret.u.val };
  let Some(ValueOf::Arr(rows)) = host::value_of_test(word) else {
    panic!("the probe answers the rows");
  };
  Ok(rows.into_iter().flatten().map(row_of).collect())
}

/// The tuple of one row, as the array of the host spells it.
fn row_of(row: ValueOf) -> RowTuple {
  let ValueOf::Arr(field_li) = row else {
    return (String::new(), String::new(), 0);
  };
  let text = |at: usize| match field_li.get(at) {
    Some(Some(ValueOf::Str(text))) => text.clone(),
    _ => String::new(),
  };
  let flags = |at: usize| match field_li.get(at) {
    Some(Some(ValueOf::U32(flags))) => *flags,
    _ => 0,
  };
  (text(0), text(1), flags(2))
}

// The model, through the conversion of the ABI.

#[test]
fn items_of_a_menu_cross_as_rows() {
  let _test = host::serial();
  let item_li = arr_of(vec![
    Some(obj_of([
      ("id", ValueOf::Str("quit".to_owned())),
      ("title", ValueOf::Str("Quit".to_owned())),
      ("checked", ValueOf::Bool(true)),
      ("enabled", ValueOf::Bool(false)),
    ])),
    Some(obj_of([("id", ValueOf::Str("about".to_owned()))])),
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
  let _test = host::serial();
  let item_li = arr_of(vec![Some(obj_of([]))]);
  let rows = probe(item_li).expect("the item crosses");
  assert_eq!(rows, vec![(String::new(), String::new(), ENABLED)]);
}

#[test]
fn a_separator_keeps_none_of_its_other_fields() {
  let _test = host::serial();
  let item_li = arr_of(vec![Some(obj_of([
    ("separator", ValueOf::Bool(true)),
    ("id", ValueOf::Str("x".to_owned())),
    ("title", ValueOf::Str("X".to_owned())),
    ("enabled", ValueOf::Bool(false)),
  ]))]);
  let rows = probe(item_li).expect("the separator crosses");
  assert_eq!(rows, vec![(String::new(), String::new(), SEPARATOR)]);
}

#[test]
fn the_items_of_a_menu_want_an_array() {
  let _test = host::serial();
  let not_an_array = u32_slot(5);
  let error = probe(not_an_array).expect_err("a number is no array of items");
  let thrown = error.expect("the host threw");
  assert_eq!(thrown.kind, raw::ERR_KIND_TYPE);
  assert!(thrown.message.contains("number"), "{}", thrown.message);
}

#[test]
fn rows_of_the_model_match_the_conversion() {
  let row_li = rows_of(vec![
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
  let row_li = rows_of(vec![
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
  let bytes = pixels_of(&rgba, 16, 16).expect("the pixels fit the icon");
  assert_eq!(bytes.len(), rgba.len());

  let short = vec![7u8; 3];
  let error = pixels_of(&short, 1, 1).expect_err("three bytes are no pixel");
  let message = error.to_string();
  assert!(message.contains("want 4 bytes, got 3"), "{message}");

  let empty: Vec<u8> = Vec::new();
  pixels_of(&empty, 0, 0).expect("an icon of no pixels is one");
  let error = pixels_of(&empty, 1, 1).expect_err("one pixel wants its bytes");
  assert!(error.to_string().contains("want 4 bytes, got 0"));

  let error = pixels_of(&rgba, u32::MAX, u32::MAX).expect_err("the shape overflows");
  assert!(error.to_string().contains("too large"));
}

#[test]
fn a_platform_without_a_tray_is_refused() {
  let error = check_support(false).expect_err("no tray on the platform");
  assert_eq!(error.to_string(), "tray unsupported on this platform");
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
fn tray_of() -> TrayOf {
  let at = call_future(desc_of("create"), &[]);
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1, "the create wakes once the round is back");
  assert_eq!(take_ops(), vec!["ui_post".to_owned()]);
  match promise_of(at.at) {
    Promise::Settled { tag, bits } => {
      assert_eq!(tag, raw::TAG_VALUE, "the create answers the wrapper");
      TrayOf {
        id: id_of(bits as raw::Value),
        wrapper: bits as raw::Value,
      }
    }
    promise => panic!("the create settled: {promise:?}"),
  }
}

/// The id of a tray, as the method of the wrapper answers it.
fn id_of(wrapper: raw::Value) -> u64 {
  let arg_li = [res_slot(wrapper)];
  let entry = host::method_entry("id");
  let (status, ret) = host::call_method(entry, &arg_li);
  assert_eq!(status, raw::OK, "{:?}", host::thrown());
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
  call_future(desc_of("iconSet"), &arg_li)
}

/// The pair of key and value of the options of a `create`.
fn pair_of(key: u32, text: &str) -> ValueOf {
  ValueOf::Arr(vec![
    Some(ValueOf::U32(key)),
    Some(ValueOf::Str(text.to_owned())),
  ])
}

#[test]
fn the_plugin_registers_its_functions() {
  let _test = host::serial();
  host::install_test();
  host::register_test();
  let names = host::registered();
  for name in ["create", "rm", "iconSet", "menuSet", "onClick"] {
    assert!(names.iter().any(|other| other == name), "{name} is in");
  }
  assert_eq!(names.len(), 5, "no function of the page is left out");
}

#[test]
fn create_makes_a_tray_on_one_round_of_the_ui_thread() {
  let _test = host::serial();
  let at = call_future(desc_of("create"), &[]);
  // The first poll posts the task of the UI thread and waits.
  assert_eq!(take_ops(), vec!["ui_post".to_owned()]);
  pending_token();
  assert_eq!(promise_of(at.at), Promise::Pending);
  // The round comes back: the create answers the wrapper of the tray.
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1);
  match promise_of(at.at) {
    Promise::Settled { tag, bits } => {
      assert_eq!(tag, raw::TAG_VALUE);
      assert_ne!(bits, 0, "the wrapper is a value");
    }
    promise => panic!("the create settled: {promise:?}"),
  }
  assert_eq!(host::res_count(), 1, "the host holds one tray");
}

#[test]
fn create_without_options_makes_a_tray_too() {
  let _test = host::serial();
  let arg_li: [Slot; 0] = [];
  let at = call_future(desc_of("create"), &arg_li);
  run_ui_tasks();
  drain_wakes();
  assert!(
    matches!(promise_of(at.at), Promise::Settled { .. }),
    "the list of the pairs is optional"
  );
}

#[test]
fn create_with_pairs_makes_a_tray_too() {
  let _test = host::serial();
  let opt_li = arr_of(vec![Some(pair_of(0, "web0")), Some(pair_of(9, "unknown"))]);
  let at = call_future(desc_of("create"), &[opt_li]);
  run_ui_tasks();
  drain_wakes();
  assert!(
    matches!(promise_of(at.at), Promise::Settled { .. }),
    "the pairs of an unknown key go unnoticed"
  );
}

#[test]
fn rm_removes_the_tray_and_its_entry() {
  let _test = host::serial();
  let tray = tray_of();
  let id = tray.id;
  let at = call_future(desc_of("rm"), &[res_slot(tray.wrapper)]);
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1);
  assert_eq!(
    promise_of(at.at),
    Promise::Settled {
      tag: raw::TAG_NONE,
      bits: 0,
    },
    "the rm answers nothing"
  );
  assert_eq!(take_ops(), vec!["ui_post".to_owned()]);
  // The tray of the id is gone, and the icon of it follows on the UI
  // thread.
  let after = icon_set(id, &[1, 2, 3, 4]);
  let thrown = match promise_of(after.at) {
    Promise::Rejected(thrown) => thrown,
    promise => panic!("the iconSet of a gone tray refuses: {promise:?}"),
  };
  assert!(
    thrown.message.contains(TRAY_GONE_TEXT),
    "{}",
    thrown.message
  );
  assert!(take_ops().is_empty(), "no round of the UI thread ran");
}

#[test]
fn rm_twice_names_the_wrapper_closed() {
  let _test = host::serial();
  let tray = tray_of();
  let at = call_future(desc_of("rm"), &[res_slot(tray.wrapper)]);
  run_ui_tasks();
  drain_wakes();
  promise_of(at.at);
  let (status, _) = call(desc_of("rm"), &[res_slot(tray.wrapper)]);
  assert_eq!(status, raw::THROW);
  let thrown = host::thrown().expect("the second rm throws");
  assert!(
    thrown.message.contains("the resource is closed"),
    "{}",
    thrown.message
  );
}

#[test]
fn a_tray_the_page_lost_goes_without_an_rm() {
  let _test = host::serial();
  let tray = tray_of();
  let id = tray.id;
  // V8 collected the wrapper: the host calls the drop of the type, and the
  // drop of the tray takes its entry out of the table of the plugin.
  host::finalize_res(host::res_count() - 1);
  let after = icon_set(id, &[1, 2, 3, 4]);
  let thrown = match promise_of(after.at) {
    Promise::Rejected(thrown) => thrown,
    promise => panic!("the iconSet of a lost tray refuses: {promise:?}"),
  };
  assert!(
    thrown.message.contains(TRAY_GONE_TEXT),
    "{}",
    thrown.message
  );
}

#[test]
fn icon_set_wants_the_bytes_of_its_shape() {
  let _test = host::serial();
  let tray = tray_of();
  let short = icon_set(tray.id, &[1, 2, 3]);
  let thrown = match promise_of(short.at) {
    Promise::Rejected(thrown) => thrown,
    promise => panic!("three bytes are no pixel: {promise:?}"),
  };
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
  assert_eq!(
    promise_of(one_pixel.at),
    Promise::Settled {
      tag: raw::TAG_NONE,
      bits: 0,
    },
  );
}

#[test]
fn menu_set_posts_the_rows_of_the_items() {
  let _test = host::serial();
  let tray = tray_of();
  let item_li = arr_of(vec![
    Some(obj_of([
      ("id", ValueOf::Str("quit".to_owned())),
      ("title", ValueOf::Str("Quit".to_owned())),
    ])),
    Some(obj_of([("separator", ValueOf::Bool(true))])),
    Some(obj_of([("id", ValueOf::Str("about".to_owned()))])),
  ]);
  let at = call_future(desc_of("menuSet"), &[u64_slot(tray.id), item_li]);
  assert_eq!(take_ops(), vec!["ui_post".to_owned()]);
  run_ui_tasks();
  assert_eq!(drain_wakes(), 1);
  assert_eq!(
    promise_of(at.at),
    Promise::Settled {
      tag: raw::TAG_NONE,
      bits: 0,
    },
  );
}

#[test]
fn menu_set_wants_an_array_of_items() {
  let _test = host::serial();
  let tray = tray_of();
  let not_an_array = u32_slot(5);
  // The items cross before the call runs: a list that is no array is the
  // exception of the entry, not of the promise.
  let (status, _) = call(desc_of("menuSet"), &[u64_slot(tray.id), not_an_array]);
  assert_eq!(status, raw::THROW);
  let thrown = host::thrown().expect("a number is no array of items");
  assert_eq!(thrown.kind, raw::ERR_KIND_TYPE);
  assert!(thrown.message.contains("number"), "{}", thrown.message);
  assert!(take_ops().is_empty(), "no round of the UI thread ran");
}

#[test]
fn on_click_mounts_the_callback_of_the_tray() {
  let _test = host::serial();
  let tray = tray_of();
  let (status, _) = call(desc_of("onClick"), &[u64_slot(tray.id), fn_slot()]);
  assert_eq!(status, raw::OK, "{:?}", host::thrown());
  assert_eq!(host::channel_count(), 1, "the callback rides in a channel");

  // A call with a callback takes the one of before away: the host lets the
  // function of the old channel go.
  let (status, _) = call(desc_of("onClick"), &[u64_slot(tray.id), fn_slot()]);
  assert_eq!(status, raw::OK);
  assert_eq!(host::channel_count(), 2);
  assert!(
    host::channel_closed_at(0),
    "the channel of the callback of before closed"
  );
  assert!(!host::channel_closed_at(1));

  // A call with nothing leaves none: the channel of before goes with it.
  let (status, _) = call(desc_of("onClick"), &[u64_slot(tray.id), host::none_slot()]);
  assert_eq!(status, raw::OK);
  assert!(host::channel_closed_at(1), "the last channel closed");

  // The callback wants a function of the page.
  let (status, _) = call(desc_of("onClick"), &[u64_slot(tray.id), u32_slot(5)]);
  assert_eq!(status, raw::THROW);
  let thrown = host::thrown().expect("a number is no callback");
  assert!(thrown.message.contains("function"), "{}", thrown.message);
}

#[test]
fn on_click_of_an_unknown_tray_is_refused() {
  let _test = host::serial();
  let (status, _) = call(desc_of("onClick"), &[u64_slot(4242), fn_slot()]);
  assert_eq!(status, raw::THROW);
  let thrown = host::thrown().expect("no tray of the id");
  assert!(
    thrown.message.contains(TRAY_GONE_TEXT),
    "{}",
    thrown.message
  );
}

#[test]
fn the_error_of_the_platform_is_the_one_the_page_sees() {
  // The platforms this version does not carry share the text of the refusal
  // with the check the create runs before it posts anything: on this
  // platform the check passes, and the text stays the one of a refusal.
  let error = check_support(false).expect_err("no tray");
  assert_eq!(error.to_string(), UNSUPPORTED_TEXT);
}
