//! The assertion of `#[export(fast)]` (0307): a signature the fast call
//! cannot take fails to compile, with the reason of it.

use trybuild::TestCases;

#[test]
fn the_fast_assertion_fails_where_the_signature_cannot() {
  let t = TestCases::new();
  t.compile_fail("tests/fast/*.rs");
}

#[test]
fn a_fast_signature_compiles_where_it_can() {
  let t = TestCases::new();
  t.pass("tests/fast_pass/*.rs");
}

#[test]
fn a_plugin_of_inner_attributes_compiles() {
  let t = TestCases::new();
  t.pass("tests/plugin/*.rs");
}
