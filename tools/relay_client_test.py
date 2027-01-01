"""Test the browser build's DirectPlay layer (port/net) against a real relay.

Builds port/net with tests/relay_client/harness.cpp for Node, builds and starts
server/relay on a free port, and plays several clients against it
(tests/relay_client/run.mjs). It does not run the game.

Needs Go and Emscripten (config/web.json). Takes about 20 seconds.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

import build_linux
import build_web
import fetch_sdl2
from common import REPO_ROOT, repo_path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output-dir", default="build/relay-client",
                        help="Output directory under build/. Each run uses a new subdirectory.")
    args = parser.parse_args()
    root = repo_path(args.output_dir).resolve()
    if not root.is_relative_to((REPO_ROOT / "build").resolve()):
        parser.error("Output must be under build/.")
    output = root / datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    output.mkdir(parents=True)

    web_config = json.loads(build_web.WEB_CONFIG.read_text())
    linux_config = json.loads(build_linux.LINUX_CONFIG.read_text())
    package, relative = linux_config["wine_include"]
    wine_include = output / "wine-include"
    build_web.wine_headers_for_wasm(
        fetch_sdl2.fetch_all(config=build_linux.LINUX_CONFIG)[package] / relative, wine_include)

    module = output / "client.mjs"
    empp = Path(build_web.emscripten_tool("em++", web_config))
    subprocess.run(
        [empp, *build_web.COMMON_FLAGS, *build_web.CXX_FLAGS, "-O1", "-isystem", wine_include,
         "-I", REPO_ROOT / "port/linux/include", *["-D" + d for d in web_config["defines"]],
         '-DAOE_BUILD_ID="test"', "-include", REPO_ROOT / "port/linux/include/aoe_linux.h",
         *(REPO_ROOT / "port/net").glob("*.cpp"), REPO_ROOT / "tests/relay_client/harness.cpp",
         "-lwebsocket.js", "-sMODULARIZE=1", "-sEXPORT_ES6=1", "-sASSERTIONS=2", "-sSAFE_HEAP=1",
         "-sSTACK_OVERFLOW_CHECK=2", "-sFORCE_FILESYSTEM=1", "-sINCOMING_MODULE_JS_API=preRun,printErr",
         "-sEXPORTED_RUNTIME_METHODS=cwrap,FS", "-o", module], check=True)

    relay = output / "aoe-relay"
    subprocess.run(["go", "build", "-o", relay, "."], cwd=REPO_ROOT / "server/relay", check=True)

    # emsdk's own Node: older ones have no WebSocket.
    emsdk = empp.parents[2]
    nodes = sorted(emsdk.glob("node/*/bin/node")) or ["node"]
    servers = [subprocess.Popen([relay, "-addr", "127.0.0.1:0"], stderr=subprocess.PIPE, text=True) for _ in range(2)]
    drains = []
    try:
        urls = []
        for i, server in enumerate(servers):
            address = re.search(r"msg=listening addr=(\S+)", server.stderr.readline()).group(1)
            urls.append(f"ws://{address}/relay")
            # The log must be drained, or the relay would stop when the pipe fills.
            with open(output / f"relay{i + 1}.log", "w") as log:
                drains.append(subprocess.Popen(["cat"], stdin=server.stderr, stdout=log))
        result = subprocess.run(
            [nodes[-1], REPO_ROOT / "tests/relay_client/run.mjs", module, urls[0], str(servers[0].pid), urls[1]],
            timeout=90, env={**os.environ, "NODE_NO_WARNINGS": "1"})
    finally:
        for server in servers:
            server.terminate()
        for process in servers + drains:
            process.wait(10)
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
