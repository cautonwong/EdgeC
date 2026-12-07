#!/usr/bin/env python3
"""EdgeC Python sidecar demo app (profile B).

Reads app host ABI v1 frames from the inherited socket fd, answers hello and
keeps running until app_will_stop.
"""

import argparse
import socket
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "sdk" / "python"))
from edge_app_sdk import AppSdk, read_frame, write_frame  # noqa: E402


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--fd", type=int, default=3, help="inherited host socket fd")
    args = parser.parse_args()

    sock = socket.socket(fileno=args.fd)
    sdk = AppSdk(sock)
    state = {"ticks": 0, "stopping": False}

    def on_event(event):
        kind = event.get("kind")
        if kind == "tick":
            state["ticks"] += 1
            if state["ticks"] == 1:
                handle, access = sdk.point_resolve("voltage")
                value, quality, _ = sdk.point_read(handle)
                sdk.log(
                    "info",
                    "python resolve handle=%d access=%s read=%s quality=%s"
                    % (handle, access, value, quality),
                )
            now = sdk.now()
            sdk.log("info", "python heartbeat tick=%d now_ms=%d" % (state["ticks"], now))
        elif kind == "app_will_stop":
            sdk.log("info", "python stopping")
            state["stopping"] = True

    sdk.set_exports(on_event=on_event)

    while True:
        request = read_frame(sock)
        fn = request.get("fn")
        if fn == "hello":
            write_frame(sock, sdk.dispatch(request))
        elif fn == "app_on_event":
            sdk.dispatch(request)
            write_frame(sock, {"id": request.get("id")})
            if state["stopping"]:
                break
        else:
            write_frame(sock, sdk.dispatch(request))

    sdk.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
