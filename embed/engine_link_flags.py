#!/usr/bin/env python3
# Writes the link flags of the engine beside its archive (1401): what a host
# of the static form needs to link `libweb0_engine_static.a`. The list is
# read off the link of the client, the host the engine ships as, so the
# flags are the ones the engine itself links with. What the archive carries
# inside stays out of the file: the objects of the closure and the archives
# they came from are the delivery's already, and the file holds the
# archives the delivery misses, the frameworks, the system libraries and
# the flags of the LTO. Nothing here is written by hand.
#
# The file travels with the archive, so its paths follow two rules (1401):
# the files of the delivery stand for the directory the file sits in (the
# standard library of C++), and everything of the tree that does not travel
# (the compiler, the SDK, the sysroot of Rust) is absolute.
#
# The Rust side of the closure is merged into the archive by
# `engine_static_merge.py`, so the file carries no list of rlibs. What it
# carries instead is the recipe a static plugin compiles with (1401): the
# rustc of the tree, the sysroot the engine itself links, and the flags the
# two kinds of crate take. The card of the static shell (1405) reads it.
#
#   engine_link_flags.py <web0_executable.ninja> <toolchain.ninja>
#                        <engine_static.ninja> <link_flag.json>
#                        <rust_lib.list> <depfile>
#
# The paths of the arguments stand for the directory the script runs in,
# which is the build directory.

import json
import os
import re
import subprocess
import sys


def token_li(text, name):
    found = re.search(r"^  " + name + r" = (.*)$", text, re.M)
    if not found:
        raise SystemExit("engine_link_flags: no " + name + " in the ninja file")
    return edge_tokens(found.group(1))


def edge_tokens(line):
    # Ninja escapes a space as `$ `, a colon as `$:` and a dollar as `$$`.
    # A scan, not a split: an escaped space is no separator, so a path of
    # the SDK with a space in it stays one token.
    token_li = []
    buf = ""
    at = 0
    while at < len(line):
        char = line[at]
        if char == "$" and at + 1 < len(line):
            nxt = line[at + 1]
            if nxt == "$":
                buf += "$"
            elif nxt == " ":
                buf += " "
            elif nxt == ":":
                buf += ":"
            else:
                # No rule for it: the dollar stands as it is, and the next
                # character is read on its own.
                buf += char
                at += 1
                continue
            at += 2
            continue
        if char == " ":
            if buf:
                token_li.append(buf)
                buf = ""
            at += 1
            continue
        buf += char
        at += 1
    if buf:
        token_li.append(buf)
    return token_li


def ninja_escape(token):
    # The way back, for the depfile this script writes: a dollar, a space
    # and a colon go out escaped, so ninja reads the token back as one path.
    return token.replace("$", "$$").replace(" ", "$ ").replace(":", "$:")


def edge_li(text, rule):
    # The explicit inputs of the edge of `rule`: the implicit and the
    # order-only ones follow the ` | ` and ` || ` of the line, and they are
    # not inputs of the link.
    found = re.search(r"^build [^:]+: " + rule + r" (.*)$", text, re.M)
    if not found:
        raise SystemExit("engine_link_flags: no edge of " + rule)
    return edge_tokens(re.split(r" \|\|? ", found.group(1))[0])


def main():
    ninja_path, toolchain_path, static_ninja_path, out_path, rust_list_path, depfile_path = (
        sys.argv[1:7]
    )
    build_dir = os.getcwd()
    text = open(ninja_path).read()
    toolchain = open(toolchain_path).read()

    def absolute(path):
        return os.path.normpath(
            path if path.startswith("/") else os.path.join(build_dir, path)
        )

    # The compiler the link runs under: the driver of the tree. The rule of
    # the link holds the path beside the tree.
    driver = re.search(r"-Wcrl,driver,(\S+)", toolchain).group(1)
    compiler = absolute(driver)

    # The flags of the link, without the ones of the driver of the tree
    # (`-Wcrl,`) and of the cache of ThinLTO, which is a directory of the
    # build tree a host of its own has no use for. The paths of the SDK are
    # of the build tree: they go absolute, for the file has to work from
    # every directory.
    ldflag_li = []
    skip = False
    for flag in token_li(text, "ldflags"):
        if skip:
            ldflag_li.append(absolute(flag))
            skip = False
            continue
        if flag.startswith("-Wcrl,"):
            continue
        if flag.startswith("-Wl,-cache_path_lto,"):
            continue
        if flag.startswith("-Wl,--thinlto-cache-policy="):
            continue
        if flag in ("-isysroot", "-L", "-F"):
            ldflag_li.append(flag)
            skip = True
            continue
        if flag[:2] in ("-L", "-F") and len(flag) > 2 and not flag[2:].startswith("/"):
            flag = flag[:2] + absolute(flag[2:])
        ldflag_li.append(flag)

    # The frameworks, strong and weak, as the link names them: one name per
    # entry, the flag beside it is the host's to write.
    framework_li = []
    weak_framework_li = []
    tokens = token_li(text, "frameworks")
    at = 0
    while at + 1 < len(tokens):
        flag, name = tokens[at], tokens[at + 1]
        if flag == "-framework":
            framework_li.append(name)
        elif flag == "-weak_framework":
            weak_framework_li.append(name)
        else:
            raise SystemExit("engine_link_flags: no flag " + flag)
        at += 2

    # The system libraries, without the prefix: `-lresolv` is `resolv`. The
    # runtime of the compiler is not here: the driver of a host adds it.
    lib_li = [
        flag[len("-l"):]
        for flag in token_li(text, "libs")
        if flag.startswith("-l")
    ]

    # The archives of the tree the link takes beside the rlibs (1401): the
    # ones the archive of the engine did not absorb. The delivery carries
    # the objects of every archive of the closure but the ones of the C++
    # standard library, and the check goes by the members: the thin archive
    # names the paths of its objects, and an archive whose members the
    # `alink` of the engine all took is in the delivery already — listing it
    # in the file would pin a host of its own to the build tree for
    # nothing. The engine's own archive is not here: the host brings the
    # one it was handed, whatever it named it.
    absorbed = {
        token for token in edge_li(open(static_ninja_path).read(), r"alink\b")
        if token.endswith(".o")
    }
    ar = absolute(re.search(r"([\w/+.-]*llvm-ar)", toolchain).group(1))
    static_lib = []
    for token in edge_li(text, r"(?:link|solink)"):
        if not (token.endswith(".a") and token.startswith("obj/")):
            continue
        if "libweb0_engine_static" in token or token in static_lib:
            continue
        members = subprocess.run(
            [ar, "t", token], cwd=build_dir, check=True, capture_output=True,
            text=True,
        ).stdout.split()
        if any(member not in absorbed for member in members):
            static_lib.append(token)

    # The Rust closure, for the merge into the archive: absolute, for the
    # list is an input of the build and travels nowhere.
    rust_lib = token_li(text, "rlibs")
    with open(rust_list_path, "w") as out:
        out.write("".join(absolute(path) + "\n" for path in rust_lib))

    # The recipe of a static plugin (1401): the rustc of the tree, the
    # sysroot the engine itself links — the one `local_rustc_sysroot` holds,
    # whose allocator shim and panic strategy the archive carries — and the
    # flags of the two kinds of crate. The sysroot stands in the path of the
    # std the engine links, the rustc and the panic in the rule of the
    # toolchain, the linker and the LTO in the flags of the link.
    std_rlib = next(
        (path for path in rust_lib if "local_rustc_sysroot" in path), None
    )
    if std_rlib is None:
        raise SystemExit(
            "engine_link_flags: no local_rustc_sysroot in the rlibs of the link"
        )
    target_sysroot = re.sub(
        r"/lib/rustlib/([^/]+)/lib/[^/]+$", "", absolute(std_rlib)
    )
    triple = re.search(r"/lib/rustlib/([^/]+)/lib/", std_rlib).group(1)
    rustc = absolute(
        re.search(
            r"([\w/.-]*third_party/rust-toolchain/bin/rustc)", toolchain
        ).group(1)
    )
    lto = next(
        (flag for flag in ldflag_li if flag.startswith("-flto=")), None
    )
    if lto is None:
        raise SystemExit("engine_link_flags: no -flto= in the flags of the link")
    lld = next(
        (flag for flag in ldflag_li if flag == "-fuse-ld=lld"), None
    )
    if lld is None:
        raise SystemExit("engine_link_flags: no -fuse-ld=lld in the flags of the link")
    panic = re.search(r"-Cpanic=([a-z-]+)", toolchain)
    if panic is None:
        raise SystemExit("engine_link_flags: no -Cpanic= in the toolchain")
    panic = panic.group(1)
    linker_flag = "-Clinker=" + compiler
    with open(out_path, "w") as out:
        json.dump(
            {
                "os": "mac",
                "compiler": compiler,
                "ldflag_li": ldflag_li,
                "framework_li": framework_li,
                "weak_framework_li": weak_framework_li,
                "lib_li": lib_li,
                "static_lib": static_lib,
                "rust": {
                    "target": triple,
                    "rustc": rustc,
                    "target_sysroot": target_sysroot,
                    "host_sysroot": os.path.dirname(os.path.dirname(rustc)),
                    "target_rustflag_li": [
                        "--sysroot=" + target_sysroot,
                        "-Zunstable-options",
                        "-Cpanic=" + panic,
                        linker_flag,
                        "-Clink-arg=" + lld,
                        "-Clink-arg=" + lto,
                    ],
                    "host_rustflag_li": [
                        "--sysroot=" + os.path.dirname(os.path.dirname(rustc)),
                        linker_flag,
                        "-Clink-arg=" + lld,
                    ],
                },
            },
            out,
            indent=2,
        )
        out.write("\n")

    # The three ninja files this run read, into the depfile: the link of the
    # client, the toolchain and the `alink` of the archive of the engine,
    # whose input set is the one the check of the absorbed archives goes by.
    # gn rewrites each of them only when its content changes, so the
    # manifest re-runs when one of the three moved, and skips the builds
    # where none did. GN writes the action no `deps` rule beside `depfile`:
    # ninja re-reads this file on every run and deletes it after, which is
    # the whole of the bookkeeping.
    with open(depfile_path, "w") as depfile:
        depfile.write(
            ninja_escape(out_path) + ": "
            + " ".join(ninja_escape(path)
                       for path in (ninja_path, toolchain_path,
                                    static_ninja_path))
            + "\n"
        )


def self_test():
    # The proof of the two transformations, for a review: an escaped space
    # keeps a path of the SDK in one token, a doubled dollar comes back as
    # one, an escaped colon joins a flag, and the escape of the depfile
    # round trips.
    assert edge_tokens("-L/Users/z/My$ SDK/usr/lib") == [
        "-L/Users/z/My SDK/usr/lib"]
    assert edge_tokens("a$$b c$:d e") == ["a$b", "c:d", "e"]
    # An escaped space is no separator, so `-F$ <path with a space>` is one
    # token of the line, in the grammar of ninja.
    assert edge_tokens("-F$ /Users/z/My$ Frameworks") == [
        "-F /Users/z/My Frameworks"]
    # The escape round trips through the scan: the doubled dollar of a
    # literal one, the escaped space, the escaped colon.
    assert ninja_escape("a$ b:c d") == "a$$$ b$:c$ d"
    assert edge_tokens(ninja_escape("a$ b:c d")) == ["a$ b:c d"]
    print("engine_link_flags: the escapes round trip")


if __name__ == "__main__":
    if "--self-test" in sys.argv[1:]:
        self_test()
    else:
        main()
