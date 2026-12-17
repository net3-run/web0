// The host of the archive form of the engine (1401): it links the static
// archive of the engine, puts the static shell of the example plugin into
// `static_plugin_li`, and runs a startup script through the boundary of
// web0_engine.h. The exit code is the one the application answered, 0 for
// the script of the test.

#include <stdio.h>

// A host of the static form carries the entry in its own executable: the
// declaration of the boundary says nothing about exporting or importing.
#define WEB0_ENGINE_STATIC
#include "web0/include/web0_engine.h"

// The shell the macro of the SDK exports beside `web0_plugin_main`, named
// after the plugin (1401): the crate is the one the library form loads, and
// the business code reads none of it.
extern int web0_plugin_static_demo(const web0_pl_host_t* host,
                                   web0_pl_plugin_t* out);

int main(int argc, const char** argv) {
  static const web0_engine_plugin_t static_li[] = {
      {"demo", web0_plugin_static_demo},
  };
  printf("web0: engine %s\n", web0_engine_version());
  const web0_engine_cfg_t cfg = {
      argc,
      argv,
      /*plugin_path_li=*/NULL,
      /*plugin_path_len=*/0,
      static_li,
      sizeof(static_li) / sizeof(static_li[0]),
  };
  return web0_engine_run(&cfg);
}
