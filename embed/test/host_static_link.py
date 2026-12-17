#!/usr/bin/env python3
# The link of the host of the archive form (1401), the way a host of its own
# does it: the rlibs of the plugin, the archive of the delivery, the flags
# of link_flag.json and nothing else of the engine. A missing entry of the
# file shows up as the undefined symbol the host would see.
#
# The rlibs come from cargo first: the recipe of the file compiles the
# plugin with the rustc of the tree, against the sysroot the engine itself
# links, with the panic strategy of the engine, so the std the plugin
# refers to is the one the archive carries. The host crates of cargo — the
# proc macro of the SDK and the build scripts — take the sysroot of the
# toolchain, which `local_rustc_sysroot` has no `proc_macro` in, so cargo
# runs with its host config and the two kinds of crate part. The run starts
# outside the tree on purpose: the config of cargo in the repository forces
# `build-std`, which the rustc of the tree cannot compile this source with.
#
#   host_static_link.py <src_dir> <host.c> <archive.a> <plugin_manifest>
#                       <link_flag.json> <out> <depfile>
#
# The paths of the arguments stand for the directory the script runs in,
# which is the build directory.

import json
import os
import shutil
import subprocess
import sys
import tempfile


def rust_lib_li(rust, manifest, target_dir):
    # The rlibs of the target crates of the plugin, in the order cargo
    # gives: the artifacts of the run whose file stands under the triple of
    # the target. The host crates — the proc macro of the SDK, its syn and
    # its quote — land in the plain `debug/`, and stay out of the link.
    env = dict(os.environ)
    env["RUSTC"] = rust["rustc"]
    # The wrapper of the tree is for the tree alone: this run answers to the
    # recipe of the file.
    env["RUSTC_WRAPPER"] = ""
    env["RUSTFLAGS"] = " ".join(rust["target_rustflag_li"])
    host_rustflags = json.dumps(rust["host_rustflag_li"], separators=(",", ":"))
    cargo_li = [
        "cargo",
        "build",
        "--manifest-path",
        os.path.abspath(manifest),
        "--target",
        rust["target"],
        "--target-dir",
        target_dir,
        "-Zhost-config",
        "-Ztarget-applies-to-host",
        "--config",
        "unstable.host-config=true",
        "--config",
        "unstable.target-applies-to-host=false",
        "--config",
        "host.rustflags=" + host_rustflags,
        "--message-format=json",
    ]
    # Cargo reads its config by the directory it runs from, so this run
    # starts outside the tree.
    work = tempfile.mkdtemp(prefix="web0_plugin_build.")
    run = subprocess.run(cargo_li, cwd=work, env=env, capture_output=True,
                         text=True)
    shutil.rmtree(work, ignore_errors=True)
    if run.returncode != 0:
        sys.stderr.write(run.stdout[-4000:] + run.stderr[-4000:])
        raise SystemExit("host_static_link: the plugin does not build")
    lib_li = []
    for line in run.stdout.splitlines():
        message = json.loads(line)
        if message.get("reason") != "compiler-artifact":
            continue
        for file in message["filenames"]:
            if not file.endswith(".rlib"):
                continue
            # `debug` is the directory of cargo's dev profile, the one this
            # run builds without a `--release` of its own.
            if os.path.sep + rust["target"] + os.path.sep + "debug" + os.path.sep not in file:
                continue
            lib_li.append(file)
            break
    if not lib_li:
        raise SystemExit("host_static_link: the plugin built no rlib")
    return lib_li


def lock_of(manifest):
    # The lockfile cargo used, up the tree from the manifest: the crate sits
    # in the workspace of the repository, whose lockfile is at its root.
    at = os.path.dirname(os.path.abspath(manifest))
    while True:
        lock = os.path.join(at, "Cargo.lock")
        if os.path.exists(lock):
            return lock
        parent = os.path.dirname(at)
        if parent == at:
            return os.path.join(os.path.dirname(os.path.abspath(manifest)),
                                "Cargo.lock")
        at = parent


def make_tokens(line):
    # Make escapes a space as `\ ` and a backslash as `\\`. A scan, not a
    # split, so a path with a space stays one token.
    token_li = []
    buf = ""
    escaped = False
    for char in line:
        if escaped:
            buf += char
            escaped = False
            continue
        if char == "\\":
            escaped = True
            continue
        if char in " \t":
            if buf:
                token_li.append(buf)
                buf = ""
            continue
        buf += char
    if escaped:
        buf += "\\"
    if buf:
        token_li.append(buf)
    return token_li


def ninja_escape(token):
    # The escape of a depfile path, in the grammar of ninja: a dollar, a
    # space and a colon go out escaped, so ninja reads the token back as
    # one path.
    return token.replace("$", "$$").replace(" ", "$ ").replace(":", "$:")


def source_li_of(target_dir, manifest):
    # The dep-info files cargo wrote for this run: make format, one per
    # artifact, the sources of the crate and of every path dependency of the
    # closure after the colon. The target crates keep theirs in the
    # directory of the triple, the host crates — the proc macro of the SDK
    # and its syn and quote — in the plain `debug/`. Some of the files carry
    # absolute paths, some paths relative to the root of the workspace: each
    # token is resolved against the roots it may stand for, and a token that
    # resolves nowhere is left out, for a depfile entry that names no file
    # would rebuild the target on every run. These are the files ninja
    # cannot see, so they become the depfile of the target and a change of
    # the plugin re-runs it.
    repo = os.path.dirname(lock_of(manifest))
    base_li = [repo, os.getcwd(), target_dir]
    source_li = set()
    for root, _, file_li in os.walk(target_dir):
        for name in file_li:
            if not name.endswith(".d"):
                continue
            text = open(os.path.join(root, name)).read()
            # A line may run over with the `\` of the make format.
            for line in text.replace("\\\n", " ").splitlines():
                if ":" not in line:
                    continue
                for token in make_tokens(line.split(":", 1)[1]):
                    if not token.endswith(".rs"):
                        continue
                    if not token.startswith("/"):
                        for base in base_li:
                            found = os.path.join(base, token)
                            if os.path.exists(found):
                                token = os.path.normpath(found)
                                break
                        else:
                            continue
                    if os.path.exists(token):
                        source_li.add(token)
    return sorted(source_li)


def main():
    src_dir, host_c, archive, manifest, flag_path, out, depfile = sys.argv[1:8]
    flags = json.load(open(flag_path))
    out_dir = os.path.dirname(os.path.abspath(flag_path))
    target_dir = os.path.join(out_dir, "plugin_cargo")

    # The rlibs of the plugin, before the archive: the members the link
    # pulls are the ones of the plugin, and the std they refer to is the one
    # the archive carries.
    lib_li = rust_lib_li(flags["rust"], manifest, target_dir)

    # The depfile of the target: the sources of the closure the run read,
    # with the manifest and its lock beside them, all escaped the way ninja
    # reads them. The `.rs` of the plugin and of the SDK are in none of the
    # inputs the target declares, and without them a change of the plugin
    # would leave the host stale; cargo still judges what to recompile
    # inside the run.
    source_li = source_li_of(target_dir, manifest)
    source_li += [os.path.abspath(manifest), lock_of(manifest)]
    with open(depfile, "w") as file:
        file.write(
            ninja_escape(out) + ": "
            + " ".join(ninja_escape(path) for path in sorted(source_li))
            + "\n"
        )

    # The SDK of the link, out of the manifest: the compile of the host uses
    # the one the archive itself was linked with, not whatever `xcrun`
    # answers today, which may be of another version.
    compiler = flags["compiler"]
    ld_li = flags["ldflag_li"]
    sdk = next(
        (ld_li[at + 1] for at, flag in enumerate(ld_li) if flag == "-isysroot"),
        None,
    )
    if sdk is None:
        raise SystemExit("host_static_link: no -isysroot in the manifest")

    # The minimum of the engine, as the flags of the link carry it: the
    # objects of the host are of the same day as the archive is.
    min_flag = next(
        (flag for flag in ld_li if flag.startswith("-mmacos-version-min")),
        None,
    )
    if min_flag is None:
        raise SystemExit("host_static_link: no version minimum in the manifest")
    host_o = out + ".o"
    subprocess.run(
        [
            compiler,
            "-isysroot",
            sdk,
            "-x",
            "c",
            "-I",
            src_dir,
            min_flag,
            "-c",
            host_c,
            "-o",
            host_o,
        ],
        check=True,
    )

    link_li = [compiler, *ld_li, host_o, *lib_li, archive]
    link_li += [
        os.path.join(out_dir, lib) for lib in flags["static_lib"]
    ]
    link_li += [
        flag
        for name in flags["framework_li"]
        for flag in ["-framework", name]
    ]
    link_li += [
        flag
        for name in flags["weak_framework_li"]
        for flag in ["-weak_framework", name]
    ]
    link_li += ["-l" + lib for lib in flags["lib_li"]]
    link_li += ["-o", out]
    subprocess.run(link_li, check=True)


def self_test():
    # The proof of the two transformations, for a review: the escapes of the
    # make format of the dep-info, and the escape of the depfile path.
    # The make escape of a space: `\ ` reads back as one path, the bare
    # spaces of the line stay the separators.
    assert make_tokens(r"/Users/z/My\ SDK/src/lib.rs /Users/z/other.rs") == [
        "/Users/z/My SDK/src/lib.rs", "/Users/z/other.rs"]
    assert make_tokens(r"a\\b c") == ["a\\b", "c"]
    assert make_tokens("a b  c") == ["a", "b", "c"]
    assert ninja_escape("/Users/z/My$ SDK$:x y") == \
        "/Users/z/My$$$ SDK$$$:x$ y"


if __name__ == "__main__":
    if "--self-test" in sys.argv[1:]:
        self_test()
    else:
        main()
