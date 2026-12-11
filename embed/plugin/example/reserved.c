// A plugin of the tests that names itself `window`: the name belongs to a
// module of the client, so the host refuses the library and keeps the
// builtin (1603).

#include "web0/include/web0_plugin.h"

WEB0_PL_EXPORT int web0_plugin_main(const web0_pl_host_t* /* host */,
                                    web0_pl_plugin_t* out) {
  out->plugin_name = "window";
  return WEB0_PL_OK;
}
