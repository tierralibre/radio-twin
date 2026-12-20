#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Operates a running twin through its control port (twin-dm32 --control-tcp PORT): the hands on the radio.

    twinctl.py PORT knob=on                     switch it on
    twinctl.py PORT tap=green tap=down          press keys, one after the other
    twinctl.py PORT press=ptt wait=2 release=ptt
    twinctl.py PORT shot=screen.png             what the display shows now
    twinctl.py PORT report                      the whole state as JSON
    twinctl.py PORT report=boot.stage           one value of it
    twinctl.py PORT quit                        stop the twin (it writes its report and files)

Every word is one command, sent in order. The twin's own actions are listed at the head of src/host/twin_dm32.c;
"wait=SECONDS" is done here. Exit status 0 when every command was taken.
"""
import json
import socket
import sys
import time


def ask(sock, line):
    sock.sendall(line.encode() + b"\n")
    buf = b""
    while not buf.endswith(b"\n.\n"):
        part = sock.recv(65536)
        if not part:
            raise OSError("the twin closed the control port")
        buf += part
    return buf[:-2].decode()


def main():
    if len(sys.argv) < 3 or not sys.argv[1].isdigit():
        sys.exit(__doc__.strip())
    bad = 0
    with socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=10) as sock:
        for word in sys.argv[2:]:
            if word.startswith("wait="):
                time.sleep(float(word[5:]))
            elif word == "report" or word.startswith("report="):
                value = json.loads(ask(sock, "report"))
                for key in word[7:].split(".") if "=" in word else []:
                    value = value[key]
                print(json.dumps(value, indent=1) if isinstance(value, (dict, list)) else value)
            else:
                answer = ask(sock, word).strip()
                if answer != "ok":
                    print("twinctl: the twin did not take %r" % word, file=sys.stderr)
                    bad += 1
                if word == "quit":
                    break
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
