#!/usr/bin/env bash

# The run of the test of the archive form of the engine (1401): the host of
# the test is the one of the build tree — its link takes the rlibs of the
# plugin from the cargo run of the target, the archive of the delivery, the
# flags of link_flag.json and nothing else of the engine — and the startup
# script imports the plugin and answers with the exit.
#
#   embed/test/host_static.sh <out_dir>

set -e
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
OUT=$1
if [ ${#OUT} -eq 0 ]; then
  echo "usage: $0 <out_dir>"
  exit 1
fi

RUSTC_WRAPPER= "$ROOT/script/build.js" web0:web0_engine_static web0:web0_engine_host_static

"$OUT/web0_engine_host_static" "$ROOT/embed/test/host_startup.js"
