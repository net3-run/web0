// Prints what a C compiler makes of the macros of the header: the ABI
// version, its halves, and the length a struct needs to hold a field.

#include <stdio.h>

#include "web0_plugin.h"

int main(void) {
  printf("%u %u %u %u %u %u %u\n",
         WEB0_PL_ABI_VERSION,
         WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION),
         WEB0_PL_ABI_MINOR(WEB0_PL_ABI_VERSION),
         (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, add_obj),
         (unsigned)WEB0_PL_FIELD_END(web0_pl_plugin_t, context_destroyed),
         (unsigned)WEB0_PL_FIELD_END(web0_pl_fn_desc_t, entry),
         (unsigned)WEB0_PL_FIELD_END(web0_pl_obj_desc_t, drop));
  return 0;
}
