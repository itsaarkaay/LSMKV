#!/usr/bin/env python3
"""Kill the server with SIGKILL mid-write, restart it, and check every key.

Rule being tested: once the server has replied OK, that write must survive.
The one command in flight when the server dies may go either way.

This covers process crashes. It cannot prove safety against power loss.
"""

import os
import random
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

PORT = 7399
ROUNDS = 12
KEYS = 400
SERVER = os.path.join(os.path.dirname(__file__), "..", "lsmkv")


def start(data_dir):
    # Tiny limits so that flushes and compactions happen constantly.
    process = subprocess.Popen(
        [SERVER, "--port", str(PORT), "--data", data_dir,
         "--flush-bytes", "4096", "--compact-ms", "50"],
        stderr=subprocess.DEVNULL,
    )
    for _ in range(100):
        try:
            return process, socket.create_connection(("127.0.0.1", PORT))
        except ConnectionRefusedError:
            time.sleep(0.05)
    process.kill()
    sys.exit("FAIL: server did not start")


def ask(sock, reader, line):
    """Send one command. Returns None if the server died before replying."""
    try:
        sock.sendall(line.encode() + b"\n")
        reply = reader.readline().decode()
    except (ConnectionError, BrokenPipeError):
        return None
    return reply.rstrip("\n") if reply.endswith("\n") else None


def expected_reply(value):
    return "NOT_FOUND" if value is None else f"VALUE {value}"


def main():
    rng = random.Random(1)
    data_dir = tempfile.mkdtemp(prefix="lsmkv-crash-")
    state = {}        # key -> last acknowledged value (None = deleted)
    in_flight = None  # (key, value) sent but never acknowledged
    acked = 0
    try:
        for round_number in range(ROUNDS + 1):
            process, sock = start(data_dir)
            reader = sock.makefile("rb")

            for key in range(KEYS):
                got = ask(sock, reader, f"GET k{key}")
                allowed = {expected_reply(state.get(key))}
                if in_flight and in_flight[0] == key:
                    allowed.add(expected_reply(in_flight[1]))
                if got not in allowed:
                    process.kill()
                    sys.exit(f"FAIL after crash {round_number}: k{key} is {got!r}, "
                             f"expected {allowed}")
                if got is not None:
                    state[key] = got[6:] if got.startswith("VALUE ") else None
            in_flight = None

            if round_number == ROUNDS:
                process.kill()
                process.wait()
                break

            threading.Timer(
                rng.uniform(0.3, 1.0), process.send_signal, [signal.SIGKILL]
            ).start()
            while True:
                key = rng.randrange(KEYS)
                if rng.random() < 0.2:
                    value, command = None, f"DELETE k{key}"
                else:
                    value = f"{acked}-" + "x" * rng.randrange(60)
                    command = f"PUT k{key} {value}"
                reply = ask(sock, reader, command)
                if reply is None:
                    in_flight = (key, value)
                    break
                if reply != "OK":
                    sys.exit(f"FAIL: {command!r} got {reply!r}")
                state[key] = value
                acked += 1

                # Reads must stay correct while flush and compaction run.
                probe = rng.randrange(KEYS)
                got = ask(sock, reader, f"GET k{probe}")
                if got is None:
                    break
                if got != expected_reply(state.get(probe)):
                    process.kill()
                    sys.exit(f"FAIL while running: k{probe} is {got!r}, "
                             f"expected {expected_reply(state.get(probe))!r}")
            process.wait()
            if process.returncode != -signal.SIGKILL:
                sys.exit(f"FAIL: server died by itself ({process.returncode})")
        print(f"PASS: {ROUNDS} crashes, {acked} acknowledged writes, none lost")
    finally:
        shutil.rmtree(data_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
