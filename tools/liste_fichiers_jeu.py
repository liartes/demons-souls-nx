#!/usr/bin/env python3
"""Writes src/platform/nx_game_files_list.inc: the name, size and SHA-256 of the game's files the port reads (BLES00932
01.00: PARAM.SFO and USRDIR's 18 folders, as nx_data.c checks them), which the console compares the player's copy with
at the first start (nx_game_files.c), as ds2-nx's tools/make_file_list.py. Only names, sizes and checksums: nothing of
the files themselves.

Usage: python3 tools/liste_fichiers_jeu.py <the disc's folder, with PS3_GAME>"""
import hashlib, os, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FOLDERS = ("chr", "facegen", "font", "map", "menu", "movie", "msg", "mtd", "obj", "other", "param", "paramdef", "parts",
           "remo", "script", "sfx", "shader", "sound")   # nx_data.c's usrdir_folders
JUNK = (".DS_Store", "Thumbs.db", "desktop.ini")


def main():
    if len(sys.argv) != 2: sys.exit(__doc__)
    game = sys.argv[1]
    paths = ["PS3_GAME/PARAM.SFO"]
    for f in FOLDERS:
        top = os.path.join(game, "PS3_GAME", "USRDIR", f)
        if not os.path.isdir(top): sys.exit(f"{top}: missing")
        for folder, _, names in os.walk(top):
            for n in names:
                if n in JUNK or n.startswith("._"): continue
                if n.endswith(".dec"): continue   # the runtime's decrypted copies of .sdat files (edat.c), not the disc's
                paths.append(os.path.relpath(os.path.join(folder, n), game).replace(os.sep, "/"))
    out = ["/* Made by tools/liste_fichiers_jeu.py: {name under the game's folder, size, SHA-256}. */"]
    total = 0
    for rel in sorted(paths):
        p = os.path.join(game, rel)
        with open(p, "rb") as fh:
            digest = hashlib.file_digest(fh, "sha256").hexdigest()
        size = os.path.getsize(p); total += size
        assert '"' not in rel and "\\" not in rel
        out.append('{"%s", %dull, "%s"},' % (rel, size, digest))
    path = os.path.join(ROOT, "src", "platform", "nx_game_files_list.inc")
    with open(path, "w", newline="\n") as fh: fh.write("\n".join(out) + "\n")
    print(f"{path}: {len(out) - 1} files, {total / 2**30:.2f} GiB")


if __name__ == "__main__":
    main()
