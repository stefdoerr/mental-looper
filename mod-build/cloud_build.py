#!/usr/bin/env python3
"""Builds the release recipe on the MOD Cloud Builder and prints the page that installs it on a MOD unit.

    python3 mod-build/cloud_build.py                      # the recipe next to it (mod-build/<plugin>.mk), the tag it names
    python3 mod-build/cloud_build.py --recipe other.mk --timeout 30

It does what builder.mod.audio/buildroot does in a browser (github.com/mod-audio/mod-cloud-builder, webserver/server.py): it sends
the recipe over socket.io as a persistent buildroot build, which builds the bundle for the Duo, the Duo X and the Dwarf (one after
another, a few minutes) and keeps them, then waits for `buildurl`, the stored build's id. <server>/install/<id> installs the build
for the unit connected over USB, from Chrome or Edge. The builder names the bundle after the recipe's file name and clones the tag
the recipe names from GitHub, so that tag must be pushed. Needs `pip install "python-socketio[client]"`.
"""
import argparse
import sys
import threading
from pathlib import Path

SERVER = "http://builder.mod.audio"     # plain http: the https listener redirects clients that are not a Chromium browser


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    recipes = sorted(Path(__file__).parent.glob("*.mk"))
    ap.add_argument("--recipe", type=Path, default=recipes[0] if len(recipes) == 1 else None, required=len(recipes) != 1,
                    help="the buildroot recipe (default: the only .mk next to this script)")
    ap.add_argument("--server", default=SERVER)
    ap.add_argument("--timeout", type=float, default=60, help="minutes to wait for the build (default: 60)")
    a = ap.parse_args()

    import socketio                     # here, so --help works without it

    done = threading.Event()
    res: dict = {}
    log: list = []
    sio = socketio.Client(reconnection=False)

    def fail(why: str) -> None:
        res.setdefault("error", why)
        done.set()

    @sio.on("buildlog")
    def _log(message):
        line = str(message).rstrip("\n")
        log.append(line)
        if line.startswith(("Starting build for", "All builds")):
            print(line, file=sys.stderr, flush=True)

    @sio.on("buildurl")
    def _url(identifier):
        res["id"] = str(identifier)
        done.set()

    @sio.on("status")
    def _status(status):
        if status == "error":
            fail("the builder reported an error")

    @sio.event
    def disconnect(*_):
        fail("the builder closed the connection")

    sio.connect(a.server, wait_timeout=30)
    try:
        sio.emit("build", {"type": "buildroot", "device": "dwarf", "persistent": True,
                           "files": {a.recipe.name: a.recipe.read_text()}})
        if not done.wait(a.timeout * 60):
            fail(f"no answer in {a.timeout:g} minutes")
    finally:
        if sio.connected:
            sio.disconnect()

    if "id" not in res:
        print(f"{a.recipe.name}: {res['error']}. The end of the builder's log:", *log[-30:], sep="\n  ", file=sys.stderr)
        return 1
    print(f"{a.server}/install/{res['id']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
