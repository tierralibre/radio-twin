#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Says which of the ports a check is about to use another program on this computer holds.

A check that finds one taken has not run. It must say so (exit status 3, a line starting HARNESS) and never report
a failed check: a twin that cannot listen, or a check that reaches some other program on that port, says nothing
about the twin.

    ports.py FIRST COUNT        prints the taken ones; exit status 1 if any
"""
import socket
import sys


def taken(first, count):
    """The ports of first .. first + count - 1 that cannot be listened on, tried the way the twin listens."""
    out = []
    for port in range(first, first + count):
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            s.bind(("127.0.0.1", port))
            s.listen(1)
        except OSError:
            out.append(port)
        finally:
            s.close()
    return out


def refuse(first, count):
    """Prints the HARNESS line and returns True when a port is taken."""
    t = taken(first, count)
    if t:
        print("HARNESS  another program on this computer holds port %s: give another --port (it takes %d in a row)"
              % (", ".join(map(str, t)), count))
    return bool(t)


if __name__ == "__main__":
    t = taken(int(sys.argv[1]), int(sys.argv[2]))
    print(" ".join(map(str, t)))
    sys.exit(1 if t else 0)
