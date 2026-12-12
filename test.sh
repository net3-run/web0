#!/usr/bin/env bash

set -e
DIR=$(realpath $0) && DIR=${DIR%/*}
cd $DIR
set -x
# --all-features
# Bun drives every tool and script test (*.test.js). The Chromium source
# tree under engine/ carries test files of its own, they stay out.
bun test --path-ignore-patterns='engine/**'
# `--no-tests=pass`: a crate skeleton has no Rust test yet, same as `cargo test`.
cargo nextest run --no-tests=pass --failure-output immediate --status-level slow --final-status-level slow --show-progress=none
