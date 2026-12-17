#!/usr/bin/env python3
# Merges the Rust side of the closure into the archive of the engine (1401):
# the object members of every rlib the engine links, skipped the metadata of
# each crate (`lib.rmeta`, `.rmeta` — the same name in every rlib, and no
# object of it), join the objects of C++ that `complete_static_lib` already
# gathered. The members of an rlib carry the hash of the crate in their
# name, so none collides with one of the archive. The result is the archive
# the delivery hands out: a host of the static form links it and the rlibs
# of its own plugin, and needs no list of the engine's.
#
# The members of an rlib are the bitcode of ThinLTO, as the objects of C++
# are: the link takes the flags of link_flag.json, and there they are.
#
#   engine_static_merge.py <archive.a> <rust_lib.list> <out.a> <llvm-ar>
#
# The paths of the arguments stand for the directory the script runs in,
# which is the build directory.

import os
import shutil
import subprocess
import sys
import tempfile


def main():
    archive, rust_list_path, out, ar = sys.argv[1:5]
    # The paths of the arguments stand for the directory the script runs
    # in, and the calls below run from the directories of the stage.
    archive, rust_list_path, out, ar = (
        os.path.abspath(path) for path in (archive, rust_list_path, out, ar)
    )
    stage = tempfile.mkdtemp(prefix="web0_engine_merge.")
    try:
        member_li = []
        # One directory per rlib: the extraction takes the names of the
        # archive, and the metadata of every crate is `lib.rmeta`, the same
        # name in all of them.
        for at, rlib in enumerate(open(rust_list_path).read().splitlines()):
            rlib = os.path.abspath(rlib)
            one = os.path.join(stage, "%04d" % at)
            os.makedirs(one)
            subprocess.run([ar, "x", rlib], cwd=one, check=True,
                           stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
            member_li += [
                os.path.join(one, name)
                for name in sorted(os.listdir(one))
                if name.endswith(".o")
            ]
        # The archive the delivery hands out starts as the one of the build,
        # and the members of Rust join it; one append, one index. The
        # response file lives in the stage directory, its own: a file in the
        # build directory shares the day with the regeneration of the tree
        # and may be swept from under the append.
        subprocess.run(["cp", os.path.abspath(archive), out], check=True)
        rsp = os.path.join(stage, "merge.rsp")
        with open(rsp, "w") as rsp_file:
            rsp_file.write("\n".join(member_li) + "\n")
        try:
            subprocess.run([ar, "r", "-c", "-s", "-D", out, "@" + rsp],
                           check=True)
        finally:
            os.remove(rsp)
    finally:
        shutil.rmtree(stage, ignore_errors=True)


main()
