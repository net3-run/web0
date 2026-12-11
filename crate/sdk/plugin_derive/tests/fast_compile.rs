//! The assertion of `#[export(fast)]` (0307): a signature the fast call
//! cannot take fails to compile, with the reason of it.

use trybuild::TestCases;

#[test]
fn the_fast_assertion_fails_where_the_signature_cannot() {
  let t = TestCases::new();
  t.compile_fail("tests/fast/*.rs");
}
