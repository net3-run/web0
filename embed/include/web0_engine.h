// The boundary between a host of the engine and web0 itself.
//
// The client reaches its users in three shapes, and all of them start here:
// the executable calls `web0_engine_run` from a few lines of main, the
// `web0_engine` library exports it to a host that loads it, and the
// `web0_engine_static` archive carries it into a host that links it (1401).
// What a host links is the C layer alone: everything else of the startup --
// the config of the command line, the windows, the plugins -- is the engine.
//
// Rules of the boundary, beside the ones of `web0_plugin.h` it builds on:
//   * C99, basic integer types and pointers only, no C++ type.
//   * The resources of the engine (the pak, the ICU data, the snapshot of
//     V8) are not in the library or the archive: the host puts them beside
//     its executable, where //content looks for them.
//   * The call blocks: it runs the startup and the message loop of the
//     windows, and answers the exit code when the application quits.
//
// C names carry the prefix `web0_engine_`, and the type of the entry of a
// plugin keeps the prefix of the plugin boundary it repeats.

#ifndef WEB0_ENGINE_H_
#define WEB0_ENGINE_H_

#include <stddef.h>

#include "web0/include/web0_plugin.h"

#ifdef __cplusplus
extern "C" {
#endif

// The export of the engine entry, on the three sides of the boundary. The
// engine defines the two entries with `WEB0_ENGINE_IMPL` in the air, a host
// of the library form declares them through the dllimport of this header,
// and a host of the static form carries the entry in its own executable,
// where the declaration says nothing. Only macOS is built and verified by
// 1401; the Windows branches are the shape the boundary takes there.
#if defined(_WIN32)
#if defined(WEB0_ENGINE_IMPL)
#define WEB0_ENGINE_EXPORT __declspec(dllexport)
#elif defined(WEB0_ENGINE_STATIC)
#define WEB0_ENGINE_EXPORT
#else
#define WEB0_ENGINE_EXPORT __declspec(dllimport)
#endif
#elif defined(__GNUC__)
#define WEB0_ENGINE_EXPORT __attribute__((visibility("default")))
#else
#define WEB0_ENGINE_EXPORT
#endif

// The entry of a plugin, the one a library names `web0_plugin_main` and a
// thin shell of the SDK names `web0_plugin_static_<plugin_name>` (1401).
typedef int (*web0_pl_main_fn)(const web0_pl_host_t* host,
                               web0_pl_plugin_t* out);

// One plugin the host brings into the process itself: the name it registers
// under is what `web0_plugin_main` fills in, and `entry` plays the part of
// the library the loader would have loaded.
typedef struct web0_engine_plugin_t {
  // UTF-8 and not empty, the name of the module `web0:<name>`.
  const char* name;
  web0_pl_main_fn entry;
} web0_engine_plugin_t;

// What a run of the engine starts from. A host fills the struct of its day
// and hands it to `web0_engine_run`.
typedef struct web0_engine_cfg_t {
  // The arguments of the process: `argv[0]` names the host itself, the one
  // after it is the startup script (0208), and the rest are its arguments.
  // The engine reads them as they came, switches included.
  int argc;
  const char* const* argv;
  // The libraries of plugins the engine loads before the startup script
  // (0302), by path. A relative path starts at the working directory of the
  // process; the names the script passes to `loadPlugin` later find what is
  // loaded here.
  const char* const* plugin_path_li;
  size_t plugin_path_len;
  // The plugins the host compiled in, registered before the first window
  // (1401). The table they join is the one of the loaded libraries: a
  // `loadPlugin` of the same name finds them there and loads no library.
  const web0_engine_plugin_t* static_plugin_li;
  size_t static_plugin_len;
} web0_engine_cfg_t;

// Runs the engine with `cfg`: the startup of //content, the startup script
// and the windows of it, until the application quits. Answers the exit code
// of the application, or the code of the refusal the run started on:
//   0  the application quit by its own wish,
//   2  `cfg` is not one to run: a null `cfg` or `argv`, an `argc` of less
//      than one, or no first argument,
//   3  the engine did not come up.
// The call answers from the thread it was made on; a host calls it once.
WEB0_ENGINE_EXPORT int web0_engine_run(const web0_engine_cfg_t* cfg);

// The version of the engine, the one its pages and its user agent name.
// The string lives as long as the process.
WEB0_ENGINE_EXPORT const char* web0_engine_version(void);

#ifdef __cplusplus
}
#endif

#endif  // WEB0_ENGINE_H_
