#!/usr/bin/env python3
"""Exit 0 only if the given built Standalone executable passes the release preflight's own marker test."""
import sys
from pathlib import Path

import live_host_preflight


def main(argv=None):
    args = list(sys.argv[1:] if argv is None else argv)
    if len(args) != 1:
        print("usage: check_quad_marker.py <standalone executable>", file=sys.stderr)
        return 2
    module = Path(args[0]).read_bytes()
    if not live_host_preflight.has_quad_lanes_marker(module):
        print("the executable does not carry exactly one NUL-delimited quad-lanes marker", file=sys.stderr)
        return 1
    print("marker present exactly once, NUL-delimited")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
