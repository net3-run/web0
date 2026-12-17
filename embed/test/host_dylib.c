// The host of the library form of the engine (1401): a program that links
// nothing of it, loads `libweb0_engine.dylib` from beside itself the way a
// host of its own does, and runs a startup script through the boundary of
// web0_engine.h. The library of the plugin is the one argument after the
// script: the engine loads it before the startup script, and the script
// names it to `loadPlugin`. The exit code is the one the application
// answered, 0 for the script of the test.

#include <dlfcn.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>

#include "web0/include/web0_engine.h"

int main(int argc, const char** argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s <startup.js> <plugin.dylib>\n", argv[0]);
    return 1;
  }
  // The engine sits beside the host: one directory, whatever the working
  // one is. `dirname` writes into its argument, so the copy takes it.
  char dir[4096];
  snprintf(dir, sizeof(dir), "%s", argv[0]);
  char path[4096];
  snprintf(path, sizeof(path), "%s/libweb0_engine.dylib", dirname(dir));
  void* engine = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!engine) {
    fprintf(stderr, "web0: the engine does not load: %s\n", dlerror());
    return 1;
  }
  int (*run)(const web0_engine_cfg_t*) =
      (int (*)(const web0_engine_cfg_t*))dlsym(engine, "web0_engine_run");
  const char* (*version)(void) =
      (const char * (*)(void))dlsym(engine, "web0_engine_version");
  if (!run || !version) {
    fprintf(stderr, "web0: the engine has no entry: %s\n", dlerror());
    return 1;
  }
  printf("web0: engine %s\n", version());
  // The arguments go as they came: the script and its arguments are the
  // ones after the host (0208), and the first of them is the library the
  // engine loads.
  const web0_engine_cfg_t cfg = {
      argc,
      argv,
      /*plugin_path_li=*/&argv[2],
      /*plugin_path_len=*/1,
      /*static_plugin_li=*/NULL,
      /*static_plugin_len=*/0,
  };
  return run(&cfg);
}
