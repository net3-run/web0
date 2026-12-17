// The entry of the executable of the client. Everything of the startup is
// the engine's: what main keeps is the one call of the boundary (1401), the
// same `web0_engine_run` the library and the static archive answer to.

#include "web0/include/web0_engine.h"

int main(int argc, const char** argv) {
  // No plugin comes with the executable: the startup script names the ones
  // it wants, and the config of the command line carries the rest.
  const web0_engine_cfg_t cfg = {
      argc, argv,
      /*plugin_path_li=*/nullptr, /*plugin_path_len=*/0,
      /*static_plugin_li=*/nullptr, /*static_plugin_len=*/0,
  };
  return web0_engine_run(&cfg);
}
