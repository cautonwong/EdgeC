#!/usr/bin/env python3
"""lang-python: minimal Python .eapp sample (ABI v2).

One-shot smoke app: hello -> resolve -> read -> publish(read+1.0) -> log.
CI runs it against the fake host in catalog/eapp_harness.py and asserts
every call.  Long-running apps keep polling with AppSdk.poll_step.
"""

import socket
import sys

from edge_app_sdk import AppSdk


def main():
    fd = 3
    args = sys.argv[1:]
    for i, arg in enumerate(args):
        if arg == "--fd" and i + 1 < len(args):
            fd = int(args[i + 1])
    sdk = AppSdk(socket.socket(fileno=fd))
    if sdk.poll_step(timeout=5.0) <= 0:
        print("lang-python: hello not received", file=sys.stderr)
        return 1
    handle, _access = sdk.point_resolve("app.lang-python.value")
    if handle != 7:
        print(f"lang-python: handle {handle} != 7", file=sys.stderr)
        return 1
    value, quality, _ts = sdk.point_read(handle)
    if value != 220.5 or quality != "good":
        print(f"lang-python: read {value!r}/{quality!r}", file=sys.stderr)
        return 1
    sdk.point_publish(handle, value + 1.0)
    sdk.log("info", "lang-python published 221.5")
    return 0


if __name__ == "__main__":
    sys.exit(main())
