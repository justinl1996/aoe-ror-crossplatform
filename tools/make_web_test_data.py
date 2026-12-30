#!/usr/bin/env python3
"""Copy an installed game into a folder that the web page can load by itself.

For testing only. Upload the folder beside index.html and open the page with
?devdata=<folder name>: it takes the game's files from there instead of asking
the player for them. The random folder name is the only secret, and the folder
holds the retail game, so do not publish the address (port/web/README.md).
"""

from __future__ import annotations

import argparse
import json
import secrets
import shutil
import sys
from pathlib import Path

from common import REPO_ROOT, repo_path

FOLDERS = ("campaign", "data", "data2", "scenario", "sound")
FILES = ("language.dll", "languagex.dll")
# The server already provides this one beside the page.
SKIPPED = ("inter_up.drs",)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("install", help="An installed copy: the folder with data2, sound and language.dll.")
    parser.add_argument("--output", default="build/web_test_data", help="Where to make the folder (default: %(default)s).")
    args = parser.parse_args()

    install = Path(args.install).expanduser().resolve()
    paths = []
    for entry in sorted(install.iterdir()) if install.is_dir() else []:
        if entry.is_dir() and entry.name.lower() in FOLDERS:
            paths += sorted(path for path in entry.rglob("*") if path.is_file() and path.name.lower() not in SKIPPED)
        elif entry.is_file() and entry.name.lower() in FILES:
            paths.append(entry)
    names = [path.relative_to(install).as_posix() for path in paths]
    # The page looks for these two by exactly these names.
    missing = [name for name in ("data2/empires.dat", "language.dll") if name not in names]
    if missing:
        print(f"{install} is not an installed copy: {' and '.join(missing)} missing.", file=sys.stderr)
        return 1

    folder = repo_path(args.output) / f"test-{secrets.token_hex(16)}"
    for path, name in zip(paths, names):
        target = folder / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
    (folder / "manifest.json").write_text(json.dumps(names, indent=0) + "\n", encoding="utf-8")
    size = sum(path.stat().st_size for path in paths)
    print(f"{len(names)} files, {size / 1e6:.0f} MB")
    print(f"Folder: {folder}")
    print(f"Open the page with: ?devdata={folder.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
