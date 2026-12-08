// Prints what a C compiler makes of the constants of the header: the ABI
// version, its halves, the length a struct needs to hold a field, and the
// values of the status and tag constants, one per line, in the order of
// CONST_LI in tests/layout.rs.

#include <stdio.h>

#include "web0_plugin.h"

int main(void) {
  printf("%u\n", WEB0_PL_ABI_VERSION);
  printf("%u\n", WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION));
  printf("%u\n", WEB0_PL_ABI_MINOR(WEB0_PL_ABI_VERSION));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, add_obj));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_plugin_t, context_destroyed));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_fn_desc_t, entry));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_obj_desc_t, drop));
  printf("%u\n", (unsigned)WEB0_PL_OK);
  printf("%u\n", (unsigned)WEB0_PL_THROW);
  printf("%u\n", (unsigned)WEB0_PL_ERR_ABI);
  printf("%u\n", (unsigned)WEB0_PL_ERR_ARG);
  printf("%u\n", (unsigned)WEB0_PL_TAG_NONE);
  printf("%u\n", (unsigned)WEB0_PL_TAG_BOOL);
  printf("%u\n", (unsigned)WEB0_PL_TAG_I32);
  printf("%u\n", (unsigned)WEB0_PL_TAG_U32);
  printf("%u\n", (unsigned)WEB0_PL_TAG_I64);
  printf("%u\n", (unsigned)WEB0_PL_TAG_U64);
  printf("%u\n", (unsigned)WEB0_PL_TAG_F64);
  printf("%u\n", (unsigned)WEB0_PL_TAG_PTR);
  printf("%u\n", (unsigned)WEB0_PL_TAG_BUF);
  printf("%u\n", (unsigned)WEB0_PL_TAG_STR);
  printf("%u\n", (unsigned)WEB0_PL_TAG_VALUE);
  printf("%u\n", (unsigned)WEB0_PL_TAG_FUTURE);
  return 0;
}
