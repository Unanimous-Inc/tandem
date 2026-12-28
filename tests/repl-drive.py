#!/usr/bin/env python3
"""Drive `tandem repl` over a pseudo-terminal and print the transcript.

    repl-drive.py <tandem> <step>...

The line editor's keys -- the arrows, Tab completion, Ctrl-C -- only exist
when the input is a terminal, and a pipe is not one. Each step is a string of
bytes written to the pty, with backslash escapes (\\n, \\t, \\r, \\x1b, ...)
understood. The driver waits for the REPL's `> ` prompt after every step, so
a compile or a completion has finished before the next key arrives, then
leaves with :quit and writes everything the terminal received to stdout.
"""

import codecs
import os
import pty
import select
import subprocess
import sys
import time

# The editor redraws the prompt as "\r> " and erases to the end of the line.
PROMPT = b"> \x1b[K"


def unescape(step):
    return codecs.decode(step.encode("utf-8"), "unicode_escape").encode("latin-1")


def main():
    if len(sys.argv) < 2:
        sys.stderr.write("usage: repl-drive.py <tandem> <step>...\n")
        return 2
    tandem, steps = sys.argv[1], sys.argv[2:]
    master, slave = pty.openpty()
    proc = subprocess.Popen([tandem, "repl"], stdin=slave, stdout=slave,
                            stderr=slave, close_fds=True)
    os.close(slave)
    out = bytearray()
    tail = bytearray()

    def read_once(timeout):
        ready, _, _ = select.select([master], [], [], timeout)
        if not ready:
            return None
        try:
            data = os.read(master, 65536)
        except OSError:
            return b""
        if data:
            out.extend(data)
            tail.extend(data)
        return data

    def wait_prompt(seconds):
        """Wait until the editor has drawn a fresh empty prompt."""
        deadline = time.time() + seconds
        while time.time() < deadline:
            data = read_once(0.2)
            if data == b"":
                return False
            if tail.endswith(PROMPT):
                return True
        return False

    def wait_echo(seconds):
        """Wait until the terminal has been quiet for a moment: the keys were
        echoed (or completed) and the editor is waiting for the next one."""
        deadline = time.time() + seconds
        quiet_until = time.time() + 0.3
        while time.time() < deadline:
            data = read_once(0.1)
            if data == b"":
                return False
            if data is not None:
                quiet_until = time.time() + 0.3
            if time.time() >= quiet_until:
                return True
        return False

    ok = wait_prompt(30)
    for step in steps:
        if not ok:
            break
        tail.clear()
        payload = unescape(step)
        os.write(master, payload)
        if payload.endswith(b"\n") or payload.endswith(b"\r"):
            ok = wait_prompt(60)
        else:
            ok = wait_echo(60)
    try:
        os.write(master, b":quit\n")
    except OSError:
        pass
    deadline = time.time() + 10
    while time.time() < deadline:
        ready, _, _ = select.select([master], [], [], 0.2)
        if not ready:
            continue
        try:
            data = os.read(master, 65536)
        except OSError:
            break
        if not data:
            break
        out.extend(data)
    try:
        proc.wait(timeout=10)
    except subprocess.TimeoutExpired:
        proc.kill()
    sys.stdout.write(out.decode("utf-8", "replace"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
