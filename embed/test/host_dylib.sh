#!/usr/bin/env bash

# The run of the test of the library form of the engine (1401): the plugin
# builds with cargo, the host of the test is the one of the build tree, and
# the startup script imports the plugin and answers with the exit.
#
#   embed/test/host_dylib.sh <out_dir>
#
# Run it from the repository: cargo reads its config from the directory it
# runs in and the ones above, and this run takes the one of the tree. (The
# link script of the static form, `host_static_link.py`, runs from a
# directory outside the tree on purpose, for the same config.)

set -e
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
OUT=$1
if [ ${#OUT} -eq 0 ]; then
  echo "usage: $0 <out_dir>"
  exit 1
fi

# The library of the example plugin: the shell of the static form rides in
# it beside `web0_plugin_main`, and the business code reads no feature.
RUSTC_WRAPPER= cargo build -p web0_plugin_example
RUSTC_WRAPPER= "$ROOT/script/build.js" web0:web0_engine web0:web0_engine_host_dylib

"$OUT/web0_engine_host_dylib" "$ROOT/embed/test/host_startup.js" \
  "$ROOT/target/debug/libweb0_plugin_example.dylib"
