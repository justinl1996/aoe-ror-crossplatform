"""Build the game for web browsers (WebAssembly) with Emscripten.

The browser port (workflow/docs/emscripten_port.md). Like the other substitute
builds, it is never evidence for config/functions/ status.

It compiles the Linux build's sources (tools/build_linux.py: the clang build's
source tree, port/sdl and port/linux) plus port/web for wasm32 with em++,
against Emscripten's SDL2 and SDL2_ttf ports:

  - Wine's Win32 headers (config/linux.json) are copied into the build tree
    and given the two CPU-specific declarations they lack for wasm32
    (CONTEXT, NtCurrentTeb), which nothing in the game uses;
  - port/web/include comes before port/linux/include, for web-only shims;
  - the output is build/web/<time>/: index.html, empiresx.js, empiresx.wasm
    and empiresx.data (the fonts).

Emscripten comes from emsdk (config/web.json says which version and where).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from pathlib import Path

import build_clang
import build_linux
import fetch_sdl2
from build_executable import source_plan
from common import REPO_ROOT, commit_version, load_build_modules, repo_path

WEB_CONFIG = REPO_ROOT / "config/web.json"
TREE_ROOTS = build_linux.TREE_ROOTS + ("port/net", "port/web")

COMMON_FLAGS = [
    "-fdeclspec",          # __declspec(...) in the sources
    "-fsigned-char",
    "-fno-strict-aliasing",
    "-fwrapv",             # signed overflow wraps, as the original's code assumed
    "-w",                  # the sources predate most of clang's warnings
]
C_FLAGS = ["-x", "c", "-std=gnu89", "-Wno-return-mismatch", "-Wno-implicit-function-declaration",
           "-Wno-implicit-int", "-Wno-int-conversion", "-Wno-incompatible-pointer-types"]
CXX_FLAGS = ["-std=gnu++98"]

# Wine's winnt.h stops for CPUs it does not know. The game never uses a
# thread context or the TEB, so wasm32/wasm64 gets placeholders.
WINE_WASM_EDITS = {
    "winnt.h": [
        ("#if !defined(CONTEXT_FULL) && !defined(RC_INVOKED)\n#error You need to define a CONTEXT for your CPU\n",
         "#if (defined(__wasm32__) || defined(__wasm64__)) && !defined(CONTEXT_FULL)\n"
         "/* aoe1-ror-decomp web build: no CPU context (unused by the game). */\n"
         "#define CONTEXT_FULL 0\n"
         "typedef struct _CONTEXT { DWORD ContextFlags; } CONTEXT, *PCONTEXT;\n"
         "#endif\n"
         "#if !defined(CONTEXT_FULL) && !defined(RC_INVOKED)\n#error You need to define a CONTEXT for your CPU\n"),
        ("#elif !defined(RC_INVOKED)\n# error You must define NtCurrentTeb() for your architecture\n",
         "#elif defined(__wasm32__) || defined(__wasm64__)\n"
         "/* aoe1-ror-decomp web build: no TEB (unused by the game). */\n"
         "static FORCEINLINE struct _TEB * WINAPI NtCurrentTeb(void)\n{\n    return 0;\n}\n"
         "#elif !defined(RC_INVOKED)\n# error You must define NtCurrentTeb() for your architecture\n"),
    ],
}


def wine_headers_for_wasm(source: Path, dest: Path) -> None:
    shutil.copytree(source, dest, symlinks=False)
    for name, edits in WINE_WASM_EDITS.items():
        path = dest / name
        text = path.read_text(errors="replace")
        for old, new in edits:
            if text.count(old) != 1:
                raise SystemExit(f"{name}: expected text not found once; Wine's headers changed?")
            text = text.replace(old, new)
        path.write_text(text)


def emscripten_tool(name: str, config: dict) -> str:
    emsdk = os.environ.get("EMSDK") or str(repo_path(config["emsdk_dir"]))
    candidate = Path(emsdk) / "upstream/emscripten" / name
    if candidate.is_file():
        return str(candidate)
    found = shutil.which(name)
    if found:
        return found
    raise SystemExit(f"{name} not found: install emsdk (see config/web.json)")


def run(command: list, cwd: Path) -> subprocess.CompletedProcess:
    return subprocess.run([str(c) for c in command], cwd=cwd, capture_output=True, text=True)


def build_id(tree: Path, flags: list) -> str:
    """Names the program: multiplayer only joins players whose builds match."""
    digest = hashlib.sha256(" ".join(map(str, flags)).encode())
    for name in TREE_ROOTS:
        for path in sorted((tree / name).rglob("*")):
            if path.is_file():
                digest.update(str(path.relative_to(tree)).encode() + b"\0" + path.read_bytes())
    return digest.hexdigest()[:16]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output-dir", default="build/web",
                        help="Output directory under build/. Each run uses a new subdirectory.")
    parser.add_argument("--debug", action="store_true",
                        help="-O0 -g with Emscripten's run-time checks (assertions, SAFE_HEAP=2 without the alignment check: the game reads its data unaligned, as wasm allows, and stack checks).")
    parser.add_argument("--memory64", action="store_true",
                        help="Build for 64-bit WebAssembly (wasm64, -sMEMORY64=1).")
    parser.add_argument("--hd-art", default="build/third_party/inter_up.drs",
                        help="The wide-screen art (UPatch HD's inter_up.drs), served beside the page. The page does not start without it.")
    parser.add_argument("--relay", metavar="ADDRESS",
                        help="The one multiplayer relay to write to the page's config.json, such as wss://relay.example.com/relay. Default: those in port/web/config.json.")
    parser.add_argument("--compile-only", action="store_true", help="Stop after compiling.")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    args = parser.parse_args()

    web_config = json.loads(WEB_CONFIG.read_text())
    linux_config = json.loads(build_linux.LINUX_CONFIG.read_text())
    sdl_config = json.loads((REPO_ROOT / "config/sdl.json").read_text())
    emcc = emscripten_tool("emcc", web_config)
    empp = emscripten_tool("em++", web_config)

    # Wine's headers: the pinned package (the system's may be another version).
    packages = fetch_sdl2.fetch_all(config=build_linux.LINUX_CONFIG)
    package, relative = linux_config["wine_include"]
    wine_source = packages[package] / relative
    sdl_packages = fetch_sdl2.fetch_all()
    web_packages = fetch_sdl2.fetch_all(config=WEB_CONFIG)

    root = repo_path(args.output_dir).resolve()
    if not root.is_relative_to((REPO_ROOT / "build").resolve()):
        parser.error("Output must be under build/.")
    output = root / datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    tree = output / "tree"
    objects_dir = output / "obj"
    objects_dir.mkdir(parents=True)
    report: dict = dict(output=str(output), compiler=run([empp, "--version"], output).stdout.splitlines()[:1])

    for name in TREE_ROOTS:
        if (REPO_ROOT / name).exists():
            build_clang.case_insensitive_view(REPO_ROOT / name, tree / name)
    report["include_aliases"] = build_clang.add_include_aliases(tree)
    report["patches"] = build_clang.apply_patches(tree)
    wine_include = output / "wine-include"
    wine_headers_for_wasm(wine_source, wine_include)

    config = json.loads((REPO_ROOT / "config/executable.json").read_text())
    plan = ([entry["source"] for entry in source_plan(config, load_build_modules())] + config["port_sources"]
            + sdl_config["sources"] + linux_config["sources"] + web_config["sources"])

    optimize = ["-O0", "-g"] if args.debug else ["-O2"]
    mem64 = ["-sMEMORY64=1"] if args.memory64 else []
    report["build_id"] = build_id(tree, [*COMMON_FLAGS, *optimize, *mem64, report["compiler"]])
    base = [*COMMON_FLAGS, *optimize, *mem64, *web_config["compile_flags"],
            "-I", tree / "port/web/include", "-I", tree / "port/linux/include", "-isystem", wine_include,
            "-I", tree / "include", "-isystem", web_packages["tinysoundfont"], *["-D" + d for d in web_config["defines"]],
            f'-DAOE_COMMIT="{commit_version()}"',
            f'-DAOE_BUILD_ID="{report["build_id"]}"',
            "-include", tree / "port/linux/include/aoe_linux.h", "-c"]

    def compile_one(source: str) -> dict:
        path = tree / source
        obj = objects_dir / (source.replace("/", "_") + ".o")
        is_c = path.suffix.lower() == ".c"
        result = run([emcc if is_c else empp, *base, *(C_FLAGS if is_c else CXX_FLAGS), "-o", obj, path], tree)
        return dict(source=source, object=str(obj), returncode=result.returncode,
                    errors=[line for line in (result.stdout + result.stderr).splitlines() if "error:" in line][:20],
                    compiled=result.returncode == 0 and obj.is_file())

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        rows = list(pool.map(compile_one, plan))
    report["sources"] = rows
    failed = [row for row in rows if not row["compiled"]]
    for row in failed:
        print(f"FAILED {row['source']}")
        for line in row["errors"][:5]:
            print("   ", line.replace(str(tree) + "/", ""))

    report["linked"] = False
    if not failed and not args.compile_only:
        fonts = output / "fonts"
        fonts.mkdir()
        for package, relative, folder in sdl_config["runtime_files"]:
            if folder == "fonts":
                shutil.copy2(sdl_packages[package] / relative, fonts / Path(relative).name)
        soundfont = output / "soundfont"
        soundfont.mkdir()
        shutil.copy2(web_packages["timgm6mb"] / "share/sounds/sf2/TimGM6mb.sf2", soundfont / "gm.sf2")
        shutil.copy2(web_packages["timgm6mb"] / "share/doc/timgm6mb-soundfont/copyright",
                     output / "soundfont-copyright.txt")
        hd_art = repo_path(args.hd_art).resolve()
        report["hd_art"] = hd_art.is_file()
        if report["hd_art"]:
            # A hard link where possible: the file is 190 MB.
            try:
                os.link(hd_art, output / "inter_up.drs")
            except OSError:
                shutil.copy2(hd_art, output / "inter_up.drs")
        else:
            print(f"WARNING: no wide-screen art at {args.hd_art}: the page will not start until "
                  "inter_up.drs is beside index.html (port/web/README.md).")
        # Read by the page when it opens, so it can be changed without a build.
        page_config = json.loads((REPO_ROOT / "port/web/config.json").read_text(encoding="utf-8"))
        if args.relay:
            page_config["relays"] = [{"name": "Relay", "address": args.relay}]
        (output / "config.json").write_text(json.dumps(page_config, indent=2) + "\n", encoding="utf-8")
        page = output / "index.html"
        link_args = [empp, *optimize, *mem64, *web_config["link_flags"],
                     *(["-sASSERTIONS=2", "-sSAFE_HEAP=2", "-sSTACK_OVERFLOW_CHECK=2"] if args.debug else []),
                     "--preload-file", f"{fonts}@/fonts", "--preload-file", f"{soundfont}@/soundfont",
                     *[row["object"] for row in rows], "-o", page]
        shell = REPO_ROOT / "port/web/shell.html"
        if shell.is_file():
            link_args += ["--shell-file", shell]
        link = run(link_args, output)
        (output / "link.log").write_text(link.stdout + link.stderr)
        report["link"] = dict(returncode=link.returncode,
                              errors=[l for l in (link.stdout + link.stderr).splitlines() if "error" in l][:60])
        report["linked"] = link.returncode == 0 and page.is_file()
        if report["linked"]:
            # The sizes behind the page's loading bar (port/web/shell.html).
            text = page.read_text(encoding="utf-8")
            for name, path in (("@GAME_SIZE@", output / "index.data"), ("@ART_SIZE@", output / "inter_up.drs")):
                text = text.replace(name, str(path.stat().st_size if path.is_file() else 0))
            # index.js only works with the index.wasm it was linked with. A new
            # address for each version keeps browsers and proxies from using an
            # old copy they stored.
            script = hashlib.sha256((output / "index.js").read_bytes() + (output / "index.wasm").read_bytes())
            text, count = re.subn(r"""(<script\b[^>]*\bsrc=["']?index\.js)(?=["'\s>])""",
                                  rf"\g<1>?v={script.hexdigest()[:16]}", text)
            if count != 1:
                raise RuntimeError(f"Expected one script tag for index.js in {page}, found {count}")
            page.write_text(text, encoding="utf-8")
        for line in report["link"]["errors"][:40]:
            print("   link:", line)
    report["summary"] = dict(sources=len(rows), compiled=len(rows) - len(failed), linked=report["linked"])
    (output / "report.json").write_text(json.dumps(report, indent=2, default=str) + "\n")
    print(json.dumps(report["summary"], indent=2))
    print(f"Page: {output / 'index.html'}" if report["linked"] else f"Report: {output / 'report.json'}")
    return 0 if (report["linked"] or (args.compile_only and not failed)) else 1


if __name__ == "__main__":
    sys.exit(main())
