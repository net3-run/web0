#!/usr/bin/env python3
# The GCS objects of a gclient tree and the conditions of its deps: which
# ones this host would have brought, and the install of the objects a
# download on disk already brought. The checks, the extraction and the marker
# files are the code of gclient itself; only the gsutil copy is answered from
# the download directory, where a resumable download puts the objects.
# usage:
#   python3 -BsE syncGcs.py plan <engine_dir> < rows.json
#   python3 -BsE syncGcs.py cond <engine_dir> < conds.json
#   python3 -BsE syncGcs.py install <engine_dir> <download_dir < plan.json
# The rows.json of plan holds the scopes of the DEPS walk,
#   {"scopes": [[vars, gcs_rows, cipd_rows], ...]},
# the effective vars of each DEPS file: its own vars under the ones of the
# parents of gclient, as gclient answers them; the built-ins of the host and
# the custom_vars of .gclient go over them here. A gcs row is
# [path, bucket, object_name, sha256sum, size_bytes, condition, output_file]
# and a cipd row is [path, condition], the paths under the source root.
# The plan answers on stdout with
#   {"needed": gcs rows, "cipd": [path, ...]},
# the conds.json of cond holds {"vars": vars, "cond_li": [condition, ...]}
# and the answer is one boolean per condition. The plan.json of install is
# the needed rows of a plan, the install reads it on stdin.

import argparse
import json
import os
import shutil
import sys
import tarfile
import zipfile

MODE, ENGINE = sys.argv[1], os.path.abspath(sys.argv[2])
SRC = os.path.join(ENGINE, "src")
sys.path.insert(0, os.path.join(SRC, "third_party", "depot_tools"))

import gclient
import gclient_eval

# The tree the way gclient sees it: its own reading of engine/.gclient gives
# the target_os and target_cpu of the solution and the custom_vars of it;
# without the file the defaults of GClient.__init__ hold, the host and its
# own cpu among them. No hand-copied table of built-ins.
os.chdir(ENGINE)
OPTIONS = argparse.Namespace(
    deps_os=None,
    spec=None,
    verbose=False,
    config_filename=".gclient",
    revisions=None,
)
ROOT = gclient.GClient.LoadCurrentConfig(OPTIONS)
if ROOT is None:
    ROOT = gclient.GClient(ENGINE, OPTIONS)
BUILTIN = ROOT.get_builtin_vars()
CUSTOM = {}
for solution in ROOT.dependencies:
    CUSTOM.update(solution.custom_vars)


def variables_of(deps_vars):
    # The order of gclient: the vars of the DEPS file, then the built-ins,
    # then the custom_vars of the solution.
    variables = dict(deps_vars)
    variables.update(BUILTIN)
    variables.update(CUSTOM)
    return variables


def ok(condition, variables):
    return not condition or gclient_eval.EvaluateCondition(condition, variables)


if MODE == "plan":
    import download_from_google_storage as dfs

    needed, cipd = [], []
    for deps_vars, gcs_rows, cipd_rows in json.load(sys.stdin)["scopes"]:
        variables = variables_of(deps_vars)
        for path, bucket, object_name, sha, size, condition, output_file in gcs_rows:
            if not ok(condition, variables):
                continue
            out_dir = os.path.join(SRC, path)
            gcs_file = object_name.replace("/", "_").replace("\\", "_")
            artifact = os.path.join(out_dir, output_file or "." + gcs_file)
            prefix = gcs_file.replace(".", "_")
            hash_file = os.path.join(out_dir, "." + prefix + "_hash")
            toggle = os.path.join(out_dir, dfs.construct_migration_file_name(object_name))
            have = open(hash_file).read().rstrip() if os.path.exists(hash_file) else None
            installed = (
                os.path.exists(artifact) and have == sha and os.path.exists(toggle)
            )
            if not installed:
                needed.append([path, bucket, object_name, sha, size, out_dir, output_file])
        for path, condition in cipd_rows:
            if ok(condition, variables):
                cipd.append(path)
    print(json.dumps({"needed": needed, "cipd": cipd}))
    sys.exit(0)

if MODE == "cond":
    doc = json.load(sys.stdin)
    variables = variables_of(doc["vars"])
    print(
        json.dumps(
            [
                ok(condition, variables) if condition else True
                for condition in doc["cond_li"]
            ]
        )
    )
    sys.exit(0)

# install: gclient downloads through gsutil; here the copy answers from the
# download directory and everything else stays the code of gclient.
import download_from_google_storage as dfs  # noqa: E402

DOWNLOAD = sys.argv[3]


class Gsutil:
    """What DownloadGoogleStorage asks of gsutil, answered from disk.

    The real gsutil answers the executable flag of an object only when the
    upload carried the metadata for it. Here every object that does not
    unpack (a tar or a zip, the kinds of _MaybeExtractArtifact) counts as
    executable, the tools among them (clang-format) run only with their bit
    set; an archive keeps the modes of its content anyway.
    """

    def __init__(self, *args, **kwargs):
        pass

    def check_call(self, *args):
        if args[0] == "cp":
            # gs://<bucket>/<object>
            object_name = args[1].split("/", 3)[3]
            shutil.copyfile(os.path.join(DOWNLOAD, object_name), args[2])
            return (0, "", "")
        if args[0] == "stat":
            object_name = args[1].split("/", 3)[3]
            local = os.path.join(DOWNLOAD, object_name)
            if not os.path.exists(local):
                return (1, "", "not downloaded here")
            packed = tarfile.is_tarfile(local) or zipfile.is_zipfile(local)
            return (0, "" if packed else "executable: 1", "")
        return (1, "", "not supported here")


dfs.Gsutil = Gsutil
for path, bucket, object_name, sha, size, out_dir, output_file in json.load(
    sys.stdin
):
    dep = gclient.GcsDependency(
        parent=ROOT,
        name="src/" + path,
        bucket=bucket,
        object_name=object_name,
        sha256sum=sha,
        output_file=output_file or None,
        size_bytes=int(size),
        custom_vars={},
        should_process=True,
        relative=False,
        condition=None,
    )
    if not dep.IsDownloadNeeded():
        print("installed already " + object_name)
        continue
    dep.DownloadGoogleStorage()
    print("installed " + object_name + " -> " + dep.output_dir)
