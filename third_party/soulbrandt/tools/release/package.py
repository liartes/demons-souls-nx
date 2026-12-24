#!/usr/bin/env python3
"""A release of the port as one zip of redistributable files (docs/54), the same zip on any machine.

  package.py check-tag TAG
      TAG is v<VERSION> (VERSION as committed at the tag), on origin/master, and the ps3recomp.pin committed with it
      names one of the fork's release tags.
  package.py build --rev REV [--ps3recomp DIR] [--host EXE] [--linux-host DIR] [--macos-host DIR] [--out DIR]
                   [--dry-run]
  package.py check-keys [--rev REV] [--ps3recomp DIR] [--range BASE..HEAD] [--file FILE ...]
  package.py name
      Prints the downloads' name, <name> below (NAME), for the workflows.
      Writes <out>/<name>-<version>-source.zip and <out>/SHA256SUMS, and leaves the zipped files in
      <out>/stage for the game-file check. REV is the release tag, or any commit for a dry run. --host: also
      <out>/<name>-<version>-windows.zip, the player's download (the next paragraph but one), and
      <out>/<name>-<version>-symbols.zip, the hosts' linker maps, which symbolize crash addresses in a
      player's report.

The player's downloads also go out under the earlier name, DemonsSoulsRecomp-<version>-windows.zip and
-linux.tar.xz: the same bytes, in SHA256SUMS too. The 0.1 versions' updates look for that name alone; each version's
update takes the one folder in the download, whatever its name (docs/130).

The zip, under <name>-<version>/: the port's tracked files at REV (without .github/, .claude/, .trail/ and
docs/); in ps3recomp/, the fork's tracked files at the pinned commit (without .github/, .trail/, docs/, scratch/,
packaging/ and the runtime's lifted SPU test programs, none of which a build of the port uses; the docs are read on
GitHub) with a copy of the pin; and release-info.txt (the
version and both commits; port/cmake/DesVersion.cmake reads it where there is no git). Nothing in either repository
is made from the game (the game-file check), so nothing in the zip is.

The player's download holds what the program needs and no more (docs/54 section 8.5). At its top: the program, named
after PRODUCT_NAME (host.yml's des_host.exe, renamed), FFmpeg's DLLs, README.md, LICENSE, recomplauncher.json
(RecompLauncher reads it there, docs/166) and licenses/. In setup/: the files of the tree that player-files.txt lists,
in the tree's layout, where the program finds setup's engine; its release-info.txt, with the program's name in exe=;
and release-files.txt, the list of the download's files, which tells the update which files are the program's
(tools/setup/des_setup/update.py, docs/105).

--linux-host DIR also writes <out>/<name>-<version>-linux.tar.xz, the Linux player's download: the same,
with DIR's files at the top (host.yml's host-linux folder: des_host, renamed, the vkd3d and FFmpeg libraries it
finds beside it, and their licences in licenses/). A tar, which keeps the execute bits that a zip unpacked by Python
loses, with the same fixed dates, owner and modes.

--macos-host DIR writes <out>/<name>-<version>-macos.tar.xz the same way from a folder with the native Mac
des_host (mac-native.yml's): the program folder tools/release/macos_native_app.py makes the Mac app from (docs/178,
step M9). Not a player's download yet.

The same REV gives the same zip: entries sorted, dated with REV's commit time, fixed permissions, LF line endings as
committed. (Deflate output can differ between zlib versions; the release workflow pins Python.) --ps3recomp takes the
fork from a local checkout instead of fetching it; --dry-run allows a revision without a pin (the port alone).
Standard library only.
"""
import argparse
import ast
import hashlib
import io
import lzma
import os
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
NAME = "Soulbrandt"   # the downloads and their top folder, docs/130 (the downloads' fixed name)
EARLIER_NAME = "DemonsSoulsRecomp"   # the player's downloads again under it, for the 0.1 versions' updates
TAG_RE = re.compile(r"^v([0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z.-]+)?)$")
VERSION_RE = re.compile(r"^[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z.-]+)?$")
FORK_TAG_RE = re.compile(r"^des-[0-9]+\.[0-9]+\.[0-9]+-[0-9]+$")
PORT_SKIP = (re.compile(r"^\.github/"), re.compile(r"^\.claude/"), re.compile(r"^\.trail/"), re.compile(r"^docs/"))
# The fork's files that no download takes: the runtime's decryptor and the tools that read encrypted packages. The
# program only opens the decrypted copies setup made (host.yml builds it with PS3RECOMP_NO_DECRYPT), and the fork builds
# the same way without the file. check_no_keys holds every download to that, and the workflow no-keys.yml every pull
# request.
KEY_SOURCES = ("libs/filesystem/edat_decrypt.c", "tools/extract_jobmods.py", "tools/pkg_extract.py")
KEY_RE = (re.compile(rb'\b(\w*KEY\w*)(?:\[16\])?\s*=\s*(?:\{|bytes\(\[|bytes\.fromhex\(")([^}\])"]*)'),
          re.compile(rb'"(NP_\w+)",\s*\{([^}]*)\}'))
HEX_NOISE = re.compile(rb"0[xX]|[,\s]")
PS3RECOMP_SKIP = (re.compile(r"^\.github/"), re.compile(r"^\.trail/"), re.compile(r"^docs/"), re.compile(r"^scratch/"),
                  re.compile(r"^packaging/"), re.compile(r"^runtime/spu/tests/out_[^/]+/"),
                  re.compile(r"^libs/filesystem/tests/test_edat_paths\.c$"), re.compile(r"^tools/test_pkg_extract\.py$"),
                  *(re.compile("^" + re.escape(p) + "$") for p in KEY_SOURCES))
PLAYER_LIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "player-files.txt")
# Of the tree's files, those at the top of the player's download (recomplauncher.json beside the program: docs/166).
PLAYER_TOP = ("LICENSE", "README.md", "recomplauncher.json")
SETUP = "setup"                         # the folder beside the program with the rest (setup_engine.cpp, update.py)
# Plain text, so the archives come out byte for byte as committed (LF) whatever this machine's git settings.
GIT_PLAIN = ["-c", "core.autocrlf=false", "-c", "core.eol=lf"]


class Error(Exception):
    pass


def git(args, cwd=ROOT, binary=False):
    p = subprocess.run(["git", *GIT_PLAIN, *args], cwd=cwd, capture_output=True, check=False)
    if p.returncode != 0:
        raise Error(f"git {' '.join(args)}: {p.stderr.decode('utf-8', 'replace').strip()}")
    return p.stdout if binary else p.stdout.decode("utf-8", "replace").strip()


def try_git(args, cwd=ROOT):
    p = subprocess.run(["git", *GIT_PLAIN, *args], cwd=cwd, capture_output=True, check=False)
    return p.stdout.decode("utf-8", "replace").strip() if p.returncode == 0 else None


def remove_tree(path):
    def retry(func, p, _exc):
        os.chmod(p, stat.S_IWRITE)
        func(p)
    try:
        if sys.version_info >= (3, 12):
            shutil.rmtree(path, onexc=retry)
        else:
            shutil.rmtree(path, onerror=retry)
    except OSError:
        pass


def parse_keys(text):
    values = {}
    for line in (text or "").splitlines():
        line = line.strip()
        if line and not line.startswith("#") and "=" in line:
            key, _, value = line.partition("=")
            values[key.strip()] = value.strip()
    return values


def read_pin(rev):
    text = try_git(["show", f"{rev}:ps3recomp.pin"])
    if text is None:
        return None, None
    pin = parse_keys(text)
    if not re.fullmatch(r"[0-9a-f]{40}", pin.get("commit", "")) or not pin.get("repo"):
        raise Error(f"ps3recomp.pin at {rev} has no valid repo= and commit= lines")
    return pin, text.replace("\r\n", "\n").rstrip("\n") + "\n"


def tree_files(tar_bytes, prefix, skip):
    """(path under prefix, mode, data) for each regular file of a `git archive` tar, minus the skipped paths."""
    files = []
    with tarfile.open(fileobj=io.BytesIO(tar_bytes), mode="r:") as tar:
        for member in tar:
            if member.isdir() or member.name == "pax_global_header" or member.type == tarfile.XGLTYPE:
                continue
            if any(rx.search(member.name) for rx in skip):
                continue
            if not member.isfile():
                raise Error(f"{member.name}: not a regular file (symbolic links are not packaged)")
            mode = 0o755 if member.mode & 0o111 else 0o644
            files.append((f"{prefix}{member.name}", mode, tar.extractfile(member).read()))
    return files


def fork_tar(pin, checkout):
    """`git archive` of the fork at the pinned commit, from a local checkout or fetched (that commit only)."""
    commit = pin["commit"]
    if checkout:
        if try_git(["cat-file", "-e", f"{commit}^{{commit}}"], cwd=checkout) is None:
            raise Error(f"{checkout} does not have the pinned commit {commit}")
        return git(["archive", "--format=tar", commit], cwd=checkout, binary=True)
    tmp = tempfile.mkdtemp(prefix="package_fork_")
    try:
        git(["init", "-q"], cwd=tmp)
        git(["fetch", "-q", "--depth", "1", "--no-tags", pin["repo"], commit], cwd=tmp)
        return git(["archive", "--format=tar", commit], cwd=tmp, binary=True)
    finally:
        remove_tree(tmp)


def fork_keys(tar_bytes):
    """(name, bytes) of each key KEY_SOURCES declare in the fork. A file or a key that has moved stops the packaging, so
    check_no_keys can never pass for having nothing to look for."""
    sources = {name: data for name, _mode, data in tree_files(tar_bytes, "", ()) if name in KEY_SOURCES}
    keys = []
    for source in KEY_SOURCES:
        if source not in sources:
            raise Error(f"ps3recomp has no {source}: KEY_SOURCES needs updating")
        found = []
        for rx in KEY_RE:
            for m in rx.finditer(sources[source]):
                digits = HEX_NOISE.sub(b"", m.group(2))
                if re.fullmatch(rb"[0-9a-fA-F]{32}", digits):
                    found.append((m.group(1).decode(), bytes.fromhex(digits.decode())))
        if not found:
            raise Error(f"{source}: no key found in it: KEY_RE needs updating")
        keys += found
    return keys


def check_no_keys(download, files, keys):
    """Stops the packaging if a download holds one of the keys, as bytes or written out in hex. It names the key and never
    prints one."""
    for path, _mode, data in files:
        written = HEX_NOISE.sub(b"", data).lower()
        for name, key in keys:
            if key in data or key.hex().encode() in written:
                raise Error(f"{download}: {path} holds {name}")


def range_blobs(rev_range):
    """(path, mode, data) of each file version that the commits of rev_range add to the history."""
    blobs = []
    for line in git(["rev-list", "--objects", rev_range]).splitlines():
        sha, _, name = line.partition(" ")
        if name and try_git(["cat-file", "-t", sha]) == "blob":
            blobs.append((name, 0o644, git(["cat-file", "blob", sha], binary=True)))
    return blobs


def cmd_check_keys(args):
    """No tracked file at REV, no file a download would take from the pinned fork, no file version added by --range and
    no --file holds a key."""
    sha = git(["rev-parse", "--verify", f"{args.rev}^{{commit}}"])
    pin, _text = read_pin(sha)
    if pin is None:
        raise Error(f"there is no ps3recomp.pin at {args.rev}")
    tar = fork_tar(pin, args.ps3recomp)
    keys = fork_keys(tar)
    port = tree_files(git(["archive", "--format=tar", sha], binary=True), "", ())
    fork = tree_files(tar, "ps3recomp/", PS3RECOMP_SKIP)
    check_no_keys("the repository", port, keys)
    check_no_keys("the files a download takes from ps3recomp", fork, keys)
    count = len(port) + len(fork)
    if args.range:
        blobs = range_blobs(args.range)
        check_no_keys(f"the commits {args.range}", blobs, keys)
        count += len(blobs)
    for path in args.file:
        with open(path, "rb") as f:
            check_no_keys(path, [(os.path.basename(path), 0o644, f.read())], keys)
        count += 1
    print(f"package: no key in {count} files ({len(keys)} checked for)")
    return 0


def write_zip(path, files, when):
    """A zip that depends only on `files` and `when`: sorted, one date, fixed attributes."""
    stamp = time.gmtime(max(when, 315532800))[:6]  # (zip dates start in 1980)
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for name, mode, data in sorted(files):
            info = zipfile.ZipInfo(name, stamp)
            info.create_system = 3  # Unix, so the permissions below are read
            info.external_attr = (stat.S_IFREG | mode) << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            zf.writestr(info, data, compresslevel=9)


def write_tar_xz(path, files, when):
    """A tar.xz that depends only on `files` and `when`: sorted, one date, owner 0, fixed modes (POSIX tar, which
    takes long paths; GNU tar, bsdtar and Python read it)."""
    with open(path, "wb") as raw:
        with lzma.open(raw, "wb", format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC64, preset=9) as xz:
            with tarfile.open(fileobj=xz, mode="w", format=tarfile.PAX_FORMAT) as tar:
                for name, mode, data in sorted(files):
                    info = tarfile.TarInfo(name)
                    info.size, info.mode, info.mtime = len(data), mode, max(when, 0)
                    info.uid = info.gid = 0
                    info.uname = info.gname = ""
                    tar.addfile(info, io.BytesIO(data))


def program_name(rev):
    """The program's file name in a player's download, without an extension: PRODUCT_NAME at rev, less what a file name
    cannot hold (des_host, as CI builds it, for a revision before the file)."""
    name = re.sub(r"[^A-Za-z0-9 ._-]", "", try_git(["show", f"{rev}:PRODUCT_NAME"]) or "").strip(" .")
    return name or "des_host"


def player_patterns():
    """player-files.txt's lines, each with its regular expression."""
    patterns = []
    with open(PLAYER_LIST, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                rx = re.escape(line).replace(r"\*\*", ".*").replace(r"\*", "[^/]*")
                patterns.append((line, re.compile(rx + r"\Z")))
    return patterns


SCRIPT_FOLDERS = ("scripts", "ps3recomp/tools")   # (the lift's scripts import from these two, build_spu.py from both)


def imported_names(source):
    """The modules a script imports, anywhere in it (build_spu.py imports inside its functions)."""
    names = set()
    for node in ast.walk(ast.parse(source)):
        if isinstance(node, ast.Import):
            names.update(a.name.split(".")[0] for a in node.names)
        elif isinstance(node, ast.ImportFrom) and node.module and not node.level:
            names.add(node.module.split(".")[0])
    return names


def check_imports(files, kept, top):
    """A kept script that imports one of the tree's scripts needs that one kept too: Python would only say so when
    setup reaches that line on a player's PC."""
    tree = {name[len(top):] for name, _mode, _data in files}
    for name, _mode, data in files:
        rel = name[len(top):]
        if rel not in kept or not rel.endswith(".py") or not rel.startswith(tuple(f + "/" for f in SCRIPT_FOLDERS)):
            continue
        for module in imported_names(data):
            for folder in SCRIPT_FOLDERS:
                if f"{folder}/{module}.py" in tree and f"{folder}/{module}.py" not in kept:
                    raise Error(f"{rel} imports {folder}/{module}.py, which player-files.txt leaves out")


def player_tree(files, top, fork):
    """Of the tree's files, what a player's download holds: PLAYER_TOP where it is, player-files.txt's under setup/.
    fork: the tree has ps3recomp/ (a dry run of a revision without a pin has not)."""
    patterns = player_patterns()
    matched, entries, kept = set(), [], set()
    for name, mode, data in files:
        rel = name[len(top):]
        if rel in PLAYER_TOP:
            entries.append((name, mode, data))
        hits = [line for line, rx in patterns if rx.match(rel)]
        matched.update(hits)
        if hits:
            kept.add(rel)
            entries.append((f"{top}{SETUP}/{rel}", mode, data))
    check_imports(files, kept, top)
    unused = [line for line, _rx in patterns if line not in matched and (fork or not line.startswith("ps3recomp/"))]
    if unused:
        raise Error(f"player-files.txt: no file for {', '.join(unused)}")
    have = {name[len(top):] for name, _mode, _data in entries}
    for desc in ("game_build.json", "game_build_linux.json", "game_build_macos.json"):
        text = next((data for name, _mode, data in entries if name.endswith(f"/des_setup/{desc}")), b"").decode("utf-8")
        for ref in re.findall(r"\{src\}/([^\"\s]+\.(?:c|cpp|def|h|tbd))\b", text):
            if f"{SETUP}/{ref}" not in have and (fork or not ref.startswith("ps3recomp/")):
                raise Error(f"{desc} uses {ref}, which player-files.txt leaves out")
    return entries


def linux_host_files(folder, top, program, flag="--linux-host"):
    """The Linux tarball's extra entries: every file in host.yml's host-linux folder but the map (in the symbols zip),
    under the same relative path at the top of the tree; des_host, as `program`, executable, the rest (libraries,
    licences) read-only data. The Mac's (--macos-host) the same way."""
    if not os.path.isfile(os.path.join(folder, "des_host")):
        raise Error(f"{flag} {folder}: no des_host in it")
    entries = []
    for base, dirs, names in os.walk(folder):
        dirs.sort()
        for n in sorted(names):
            path = os.path.join(base, n)
            if os.path.islink(path) or not os.path.isfile(path):
                raise Error(f"{flag}: {path} is not a regular file")
            rel = os.path.relpath(path, folder).replace(os.sep, "/")
            if rel.endswith(".map"):
                continue
            with open(path, "rb") as f:
                entries.append((top + (program if rel == "des_host" else rel), 0o755 if rel == "des_host" else 0o644,
                                f.read()))
    return entries


def cmd_check_tag(args):
    m = TAG_RE.match(args.tag)
    if not m:
        raise Error(f"{args.tag}: not a release tag (v<major>.<minor>.<patch>, optionally -<pre-release>)")
    if try_git(["rev-parse", "--verify", "-q", f"refs/tags/{args.tag}"]) is None:
        raise Error(f"there is no tag {args.tag} here")
    problems = []
    version = try_git(["show", f"{args.tag}:VERSION"])
    if version is None:
        problems.append("there is no VERSION file at the tag")
    elif version.strip() != m.group(1):
        problems.append(f"VERSION at the tag says {version.strip()}, the tag says {m.group(1)}")
    if try_git(["rev-parse", "--verify", "-q", "refs/remotes/origin/master"]) is None:
        problems.append("origin/master is not known here (fetch it)")
    elif subprocess.run(["git", "merge-base", "--is-ancestor", args.tag, "refs/remotes/origin/master"], cwd=ROOT,
                        capture_output=True, check=False).returncode != 0:
        problems.append(f"{args.tag} is not on origin/master")
    if try_git(["cat-file", "-t", f"refs/tags/{args.tag}"]) != "tag":
        print(f"note: {args.tag} is a lightweight tag; the scheme uses annotated ones (git tag -a)")
    pin, _ = read_pin(args.tag)
    if pin is None:
        problems.append("there is no ps3recomp.pin at the tag")
    elif not FORK_TAG_RE.match(pin.get("tag", "")):
        problems.append(f"ps3recomp.pin at the tag names no fork release tag (tag={pin.get('tag', '')})")
    for p in problems:
        print(f"::error::{p}" if os.environ.get("GITHUB_ACTIONS") == "true" else f"package: {p}", file=sys.stderr)
    if not problems:
        print(f"{args.tag}: version {m.group(1)}, on origin/master, ps3recomp {pin['tag']} ({pin['commit'][:12]})")
    return 1 if problems else 0


def host_files(exe, top, program):
    """The player's zip's extra entries, at the top of the tree: the host exe as `program`, and what host.yml stages
    beside it: FFmpeg's DLLs for the movies and mods' sound files (avcodec-*.dll, avformat-*.dll, swresample-*.dll,
    avutil-*.dll), libusb-1.0.dll for the Switch 2
    controllers over USB, and licenses/ with their licences."""
    if not os.path.isfile(exe):
        raise Error(f"--host {exe}: no such file")
    folder = os.path.dirname(os.path.abspath(exe))
    with open(exe, "rb") as f:
        entries = [(top + program, 0o755, f.read())]
    for n in sorted(os.listdir(folder)):
        if re.fullmatch(r"(avcodec|avformat|swresample|avutil)-\d+\.dll|libusb-1\.0\.dll", n) and \
                os.path.isfile(os.path.join(folder, n)):
            with open(os.path.join(folder, n), "rb") as f:
                entries.append((top + n, 0o644, f.read()))
    licenses = os.path.join(folder, "licenses")
    for base, dirs, names in os.walk(licenses):
        dirs.sort()
        for n in sorted(names):
            path = os.path.join(base, n)
            if os.path.islink(path) or not os.path.isfile(path):
                raise Error(f"--host: {path} is not a regular file")
            rel = os.path.relpath(path, folder).replace(os.sep, "/")
            with open(path, "rb") as f:
                entries.append((top + rel, 0o644, f.read()))
    return entries


MANIFEST = f"{SETUP}/release-files.txt"


def host_maps(exe, linux_folder, macos_folder=None):
    """The hosts' linker maps, for the symbols zip: (path in it, data)."""
    maps = []
    for rel, path in (("windows/des_host.map", os.path.splitext(exe)[0] + ".map" if exe else None),
                      ("linux/des_host.map", os.path.join(linux_folder, "des_host.map") if linux_folder else None),
                      ("macos/des_host.map", os.path.join(macos_folder, "des_host.map") if macos_folder else None)):
        if path and os.path.isfile(path):
            with open(path, "rb") as f:
                maps.append((rel, f.read()))
    return maps


def manifest(files, top):
    """setup/release-files.txt for a zip of `files` (itself listed too): the update swaps the names at the top of the
    install that it lists, and leaves the player's own files alone (docs/105)."""
    names = sorted({f[0][len(top):] for f in files} | {MANIFEST})
    text = ("# Written by tools/release/package.py: the files of this release, which an update replaces (docs/105).\n"
            + "".join(n + "\n" for n in names))
    return (top + MANIFEST, 0o644, text.encode())


def cmd_build(args):
    sha = git(["rev-parse", "--verify", f"{args.rev}^{{commit}}"])
    when = int(git(["log", "-1", "--format=%ct", sha]))
    m = TAG_RE.match(args.rev)
    if m:
        version = m.group(1)
    else:
        base = (try_git(["show", f"{sha}:VERSION"]) or "0.0.0").strip()
        if not VERSION_RE.match(base):
            raise Error(f"VERSION at {args.rev} is not a version: {base!r}")
        version = f"{base}{'.' if '-' in base else '-'}dev+g{sha[:9]}"
    top = f"{NAME}-{version}/"
    files = tree_files(git(["archive", "--format=tar", sha], binary=True), top, PORT_SKIP)
    pin, pin_text = read_pin(sha)
    keys = []
    info = [f"# Written by tools/release/package.py: which source this is (docs/54). Builds read it where there is",
            f"# no git (port/cmake/DesVersion.cmake).", f"version={version}", f"commit={sha}"]
    if pin is None:
        if not args.dry_run:
            raise Error(f"there is no ps3recomp.pin at {args.rev}: a release needs one")
        print(f"note: no ps3recomp.pin at {args.rev}; the dry run packages the port alone")
    else:
        tar = fork_tar(pin, args.ps3recomp)
        keys = fork_keys(tar)
        fork = tree_files(tar, f"{top}ps3recomp/", PS3RECOMP_SKIP)
        files += fork
        files.append((f"{top}ps3recomp/ps3recomp.pin", 0o644, pin_text.encode()))
        info += [f"ps3recomp_tag={pin.get('tag', 'none')}", f"ps3recomp_commit={pin['commit']}"]
    files.append((f"{top}release-info.txt", 0o644, ("\n".join(info) + "\n").encode()))
    names = [f[0] for f in files]
    if len(names) != len(set(names)):
        raise Error("two packaged files have the same path")

    out = os.path.abspath(args.out)
    stage = os.path.join(out, "stage")
    if os.path.exists(stage):
        remove_tree(stage)
    for name, _mode, data in files:
        dest = os.path.join(stage, *name.split("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, "wb") as f:
            f.write(data)
    zips = [(f"{NAME}-{version}-source.zip", files)]
    program = program_name(sha)
    tree = player_tree(files, top, pin is not None) if args.host or args.linux_host or args.macos_host else []

    def release_info(exe):
        """setup/release-info.txt in a player's download: the source's, and the program's file name (update.py)."""
        return (f"{top}{SETUP}/release-info.txt", 0o644, ("\n".join(info + [f"exe={exe}"]) + "\n").encode())

    if args.host:
        player = tree + host_files(args.host, top, program + ".exe") + [release_info(program + ".exe")]
        names = [f[0] for f in player]
        if len(names) != len(set(names)):
            raise Error("--host: a file beside the exe has the path of a packaged file")
        zips.append((f"{NAME}-{version}-windows.zip", player + [manifest(player, top)]))
    maps = host_maps(args.host, args.linux_host, args.macos_host)
    if maps:
        zips.append((f"{NAME}-{version}-symbols.zip",
                     [(f"{NAME}-{version}-symbols/{rel}", 0o644, data) for rel, data in maps]))
    sums = []
    for zip_name, zipped in zips:
        check_no_keys(zip_name, zipped, keys)
        write_zip(os.path.join(out, zip_name), zipped, when)
        with open(os.path.join(out, zip_name), "rb") as f:
            digest = hashlib.sha256(f.read()).hexdigest()
        sums.append(f"{digest}  {zip_name}\n")
        size = os.path.getsize(os.path.join(out, zip_name))
        print(f"package: {zip_name}: {len(zipped)} files, {size / 1e6:.1f} MB, sha256 {digest}")
        if zip_name.endswith("-windows.zip"):
            sums.append(earlier_copy(out, zip_name, digest))

    for system, folder in (("linux", args.linux_host), ("macos", args.macos_host)):
        if not folder:
            continue
        flag = f"--{system}-host"
        tar_name = f"{NAME}-{version}-{system}.tar.xz"
        tarred = tree + linux_host_files(folder, top, program, flag) + [release_info(program)]
        names = [f[0] for f in tarred]
        if len(names) != len(set(names)):
            raise Error(f"{flag}: a file of the host folder has the path of a packaged file")
        tarred.append(manifest(tarred, top))   # the update's list of program files, as in the Windows zip
        check_no_keys(tar_name, tarred, keys)
        write_tar_xz(os.path.join(out, tar_name), tarred, when)
        with open(os.path.join(out, tar_name), "rb") as f:
            digest = hashlib.sha256(f.read()).hexdigest()
        sums.append(f"{digest}  {tar_name}\n")
        size = os.path.getsize(os.path.join(out, tar_name))
        print(f"package: {tar_name}: {len(tarred)} files, {size / 1e6:.1f} MB, sha256 {digest}")
        if system == "linux":
            sums.append(earlier_copy(out, tar_name, digest))
    with open(os.path.join(out, "SHA256SUMS"), "w", encoding="ascii", newline="\n") as f:
        f.writelines(sums)
    print(f"package: version {version}" + (f", ps3recomp {pin.get('tag')} ({pin['commit'][:12]})" if pin else ""))
    return 0


def earlier_copy(out, name, digest):
    """A copy of the player's download `name` (NAME-...) under EARLIER_NAME, for the 0.1 versions' updates, which
    look for that name alone; its SHA256SUMS line."""
    copy = EARLIER_NAME + name[len(NAME):]
    shutil.copyfile(os.path.join(out, name), os.path.join(out, copy))
    print(f"package: {copy}: a copy of {name}")
    return f"{digest}  {copy}\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("check-tag", help="check a release tag before packaging it")
    c.add_argument("tag")
    b = sub.add_parser("build", help="write the zip, SHA256SUMS and the staged files")
    b.add_argument("--rev", default="HEAD", help="the release tag, or any commit for a dry run (default HEAD)")
    b.add_argument("--ps3recomp", help="a checkout of the fork that has the pinned commit (default: fetch it)")
    b.add_argument("--host", help="des_host.exe (host.yml's): also write the Windows zip with it")
    b.add_argument("--linux-host", help="host.yml's host-linux folder: also write the Linux tar.xz with it")
    b.add_argument("--macos-host", help="a folder with the native Mac des_host: also write the Mac tar.xz with it")
    b.add_argument("--out", default=os.path.join(ROOT, "dist"), help="output folder (default dist/)")
    b.add_argument("--dry-run", action="store_true", help="allow a revision without ps3recomp.pin")
    k = sub.add_parser("check-keys", help="check that the repository and the downloads hold no key")
    k.add_argument("--rev", default="HEAD", help="the commit to check (default HEAD)")
    k.add_argument("--ps3recomp", help="a checkout of the fork that has the pinned commit (default: fetch it)")
    k.add_argument("--range", help="also every file version these commits add (BASE..HEAD)")
    k.add_argument("--file", action="append", default=[], help="also this file, such as the built program")
    sub.add_parser("name", help="print the downloads' name")
    args = ap.parse_args(argv)
    if args.cmd == "name":
        print(NAME)
        return 0
    try:
        return {"check-tag": cmd_check_tag, "check-keys": cmd_check_keys, "build": cmd_build}[args.cmd](args)
    except Error as e:
        print(f"package: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
