//! The vocabulary against the names, the default grants and the checks of a
//! subset, including through the C interface the client uses.

use std::{ffi::c_char, slice::from_raw_parts};

use web0_core::{
  Cap, CapSet, UnknownName,
  ffi::{Text, web0_cap_all, web0_cap_app_page, web0_cap_name, web0_cap_of_name, web0_cap_subset},
};

/// A span of text for the C interface.
fn text(name: &str) -> Text {
  Text {
    at: name.as_ptr().cast::<c_char>(),
    len: name.len(),
  }
}

#[test]
fn every_name_finds_its_bit_and_no_other() {
  // One pass over the vocabulary: each name finds itself, and the bits are
  // distinct and fill the set.
  let mut seen = 0;
  for cap in Cap::ALL {
    assert_eq!(Cap::of_name(cap.name()), Some(cap));
    assert_eq!(seen & cap.bit(), 0, "a bit is taken twice");
    seen |= cap.bit();
    assert_eq!(
      unsafe { web0_cap_of_name(text(cap.name())) },
      cap.bit() as i32
    );
  }
  assert_eq!(seen, CapSet::ALL.bits());
  assert_eq!(seen, web0_cap_all());
}

#[test]
fn a_name_out_of_the_vocabulary_is_refused() {
  for name in ["", "win", "win:", "win:Read", "win:delete", " win:read"] {
    assert_eq!(Cap::of_name(name), None);
    assert_eq!(unsafe { web0_cap_of_name(text(name)) }, -1);
  }
}

#[test]
fn parsing_wants_every_name_in_the_vocabulary() {
  assert_eq!(CapSet::parse(&[]), Ok(CapSet::NONE));
  assert_eq!(CapSet::parse(&["win:read"]), Ok(CapSet::of(Cap::WinRead)));
  let both = CapSet::parse(&["win:read", "win:write"]);
  assert_eq!(both, Ok(CapSet::app_page()));
  // The first wrong name is the error, with names that repeat or come out of
  // order around it.
  assert_eq!(
    CapSet::parse(&["win:write", "win:delete", "win:read"]),
    Err(UnknownName("win:delete"))
  );
  assert_eq!(
    UnknownName("win:delete").to_string(),
    "`win:delete` is not a capability"
  );
}

#[test]
fn an_app_page_gets_reading_and_writing_its_own_window() {
  let page = CapSet::app_page();
  assert_eq!(page.to_string(), "win:read win:write");
  assert!(page.has(Cap::WinRead) && page.has(Cap::WinWrite));
  for cap in [
    Cap::WinShape,
    Cap::WinCreate,
    Cap::WinOthers,
    Cap::MsgHost,
    Cap::AppLifecycle,
  ] {
    assert!(!page.has(cap));
  }
  assert_eq!(web0_cap_app_page(), page.bits());
}

#[test]
fn a_subset_holds_nothing_the_other_lacks() {
  let page = CapSet::app_page();
  assert!(page.subset_of(CapSet::ALL));
  assert!(CapSet::NONE.subset_of(page));
  assert!(page.subset_of(page));
  assert!(!CapSet::ALL.subset_of(page));
  let more = page.with(Cap::WinCreate);
  assert!(!more.subset_of(page));
  assert_eq!(page.missing(more), CapSet::of(Cap::WinCreate));
  assert_eq!(more.missing(page), CapSet::NONE);
  assert!(!web0_cap_subset(more.bits(), page.bits()));
  assert!(web0_cap_subset(page.bits(), more.bits()));
}

#[test]
fn a_set_from_bits_keeps_only_the_vocabulary() {
  let all = CapSet::from_bits(u32::MAX);
  assert_eq!(all, CapSet::ALL);
  assert_eq!(all.without(Cap::MsgHost).bits() & !all.bits(), 0);
  assert!(!all.without(Cap::MsgHost).has(Cap::MsgHost));
  assert!(all.without(Cap::MsgHost).subset_of(all));
  assert!(CapSet::NONE.is_empty());
  assert!(!all.is_empty());
  // The order of the names is the order of the bits, whatever order the
  // names came in.
  assert_eq!(
    CapSet::parse(&["win:write", "app:lifecycle", "win:read"])
      .unwrap()
      .to_string(),
    "win:read win:write app:lifecycle"
  );
}

#[test]
fn a_name_of_a_bit_reads_back() {
  for cap in Cap::ALL {
    let span = web0_cap_name(cap.bit());
    let name = unsafe { from_raw_parts(span.at.cast::<u8>(), span.len) };
    assert_eq!(name, cap.name().as_bytes());
  }
  let none = web0_cap_name(0);
  assert!(none.at.is_null() && none.len == 0);
  let both = web0_cap_name(CapSet::app_page().bits());
  assert!(both.at.is_null() && both.len == 0);
}
